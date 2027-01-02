#include "graphics/picture/control/frameRateCap.h"
#include "graphics/picture/control/imageOptions.h"

#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/optionRoom.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/qssr/limits.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>

// One function a row, called by Resolve at the end. A rule that repeats one of the engine's names the place it repeats.
namespace Picture::Control {

namespace RR = RenderResolution;

namespace {

// What the rules look at: the arguments, and what several rows make of them.
struct Ask {
	const TitleCaps&     caps;
	const ImageSettings& want;
	const DisplayState&  disp;
	const MemBudget&     mem;
	bool                 kyty;      // one of Kyty's upscalers is chosen
	bool                 pssr_only; // TitleCaps::PssrOnly: choosing an upscaler means PSSR
	bool                 pssr;      // PSSR is asked for, by the Source row or by pssr_only
	bool                 on_pssr;   // and it can run: the title has the path, and a Kyty upscaler works on it, or will
};
Ask AskOf(const TitleCaps& caps, const ImageSettings& want, const DisplayState& disp, const MemBudget& mem) {
	const bool kyty      = want.upscaler != UpscalerKind::Game;
	const bool pssr_only = caps.PssrOnly();
	const bool pssr      = want.source == Source::Pssr || (pssr_only && kyty);
	return {caps, want, disp, mem, kyty, pssr_only, pssr, pssr && caps.pssr_path && (kyty || caps.picks_upscaler)};
}

bool MakoChosen(const Ask& a) {
	return IsMako(a.want.framegen);
}

std::string Needs(RowKey row, const char* value) {
	return std::string("needs:") + RowName(row) + "=" + value;
}
std::string NotWith(RowKey row, const char* value) {
	return std::string("not_with:") + RowName(row) + "=" + value;
}

// A row with all its options at once; the rules after it change single options.
RowPlan& SetRow(Plan& p, RowKey k, bool visible, When when, int selected = -1) {
	auto& r    = p.Row(k);
	r.visible  = visible;
	r.when     = when;
	r.selected = selected;
	for (auto& o: r.options) o.when = when;
	return r;
}
// An option a rule names, by its menu-file value. One that has left the catalog does not compile, instead of dropping the rule.
struct Named {
	RowKey row;
	size_t index = 0;
	consteval Named(RowKey k, std::string_view value): row(k) {
		const auto& options = Catalog::kRows[static_cast<size_t>(k)];
		while (value != options.options[index].value) index++; // (past the last one: not a constant expression)
	}
};
OptionState& Option(Plan& p, Named o) {
	return p.Row(o.row).options[o.index];
}
void Off(OptionState& o, std::string reason) {
	if (o.unusable.empty() && !OfAnotherChoice(reason)) o.unusable = reason;
	if (!o.ok) return; // the first reason found is the one shown
	o.ok     = false;
	o.reason = std::move(reason);
}

// ---- size and memory ----
// The height of the upscaled picture, by the rule of the run (Choices::LinesWith).
int OutputHeight(const Ask& a, UpscalerKind u, int output) {
	const bool kyty = u != UpscalerKind::Game;
	if (kyty && a.caps.pass_output_h > 0) return a.caps.pass_output_h;
	return kyty ? LinesMade(a.caps, a.mem, output) : a.caps.output_h;
}

struct Added { // MiB Kyty adds to the game's memory
	int  upscaler = 0, framegen = 0, source = 0;
	bool partial  = false; // a part is not measured
	[[nodiscard]] int Total() const { return upscaler + framegen + source; }
};
Added AddedMiB(const Ask& a, UpscalerKind u, int output, FrameGenMode fg, Source src) {
	Added m;
	if (u != UpscalerKind::Game && (a.caps.profile || a.pssr_only)) {
		const int mib = UpscalerAddsMiB(a.caps, u, a.want.render_h, OutputHeight(a, u, output), a.mem.fit);
		m.upscaler    = std::max(mib, 0);
		m.partial     = mib < 0;
	}
	const int own = a.caps.framegen_mib[static_cast<size_t>(fg)];
	m.framegen    = std::max(own, 0);
	m.partial     = m.partial || own < 0;
	m.source   = (src == Source::Pssr || a.pssr_only) && a.caps.pssr_path && u != UpscalerKind::Game ? a.caps.pssr_mib : 0;
	return m;
}
// Shows what the option adds. Nothing where a part is not measured.
void SetMiB(OptionState& o, const Added& m) {
	if (!m.partial) o.mib = m.Total();
}
// Says that it will wait for memory. Not of one for the next start: what is free now says nothing of that.
void SayWaits(OptionState& o, const char* code, const OptionRoom::Wait& wait) {
	if (!o.ok || o.when == When::NextStart || wait.short_by == 0) return;
	o.memory.push_back(std::string(code) + ":+" + std::to_string(wait.short_by));
	if (!wait.way.empty()) o.memory.push_back("memory_fits:" + wait.way);
}
void Totals(const Ask& a, const OptionRoom& room, Plan& p) {
	const Added now  = AddedMiB(a, a.want.upscaler, a.want.output, a.want.framegen, a.want.source);
	const int   need = room.NeedMiB(a.want.upscaler);
	p.output_h       = OutputHeight(a, a.want.upscaler, a.want.output);
	// (the line shows what is left: that is by the figures that a start goes by, which can be others than the ones shown)
	if (a.mem.budget_mib >= 0) p.budget_mib = now.Total() + a.mem.budget_mib - (a.want.upscaler == UpscalerKind::Game ? a.mem.own_mib : 0) - std::max(need, 0) - now.framegen;
	p.upscaler_mib  = now.upscaler;
	p.framegen_mib  = now.framegen;
	p.source_mib    = now.source;
	p.kyty_mib      = now.Total();
	p.mib_partial   = now.partial;
}

// ---- the rows ----
// Kyty holds a game's table of render sizes through the game's own FSR 3 (titles/resolutionTable.h), which does not run on its PSSR path: there the game chooses.
bool TableLeftToGame(const Ask& a) {
	return a.caps.backend == Backend::Table && a.on_pssr;
}
// Render resolution, its value, and Lowest.
void RenderRows(const Ask& a, Plan& p) {
	const auto& caps = a.caps;
	// Without a backend, preset patches still give Fixed heights from the next start.
	const bool presets = caps.backend == Backend::None && caps.preset_rows;
	const bool shown   = caps.backend != Backend::None || presets;
	// PSSR takes its render size at start (pssrUnlockInstall.h writes the scale before the game runs), unless the live scale works on it.
	const When     when = caps.backend_live && !(a.on_pssr && !caps.pssr_live) ? When::Apply : When::NextStart;
	const RR::Kind kind = a.want.render.kind;
	const bool     percent = caps.backend == Backend::Bounds; // (of the upper limit; everywhere else a former Scale line is a height)
	const int      sel  = kind == RR::Kind::Scale && percent ? 1 : kind == RR::Kind::Fixed || kind == RR::Kind::Scale ? 2 : 0;
	auto&          r    = SetRow(p, RowKey::Render, shown, when, sel);
	if (caps.backend_unavailable) r.reason = "other_version";
	if (auto& scale = Option(p, {RowKey::Render, "scale"}); !percent) {
		Off(scale, "no_hook");
		scale.hidden = true;
	}
	// The level table is the 4K output's: at another output the game's own choice stays (titles/resolutionTable.h).
	if (caps.backend == Backend::Table && caps.output_h != 2160) {
		Off(Option(p, {RowKey::Render, "fixed"}), Needs(RowKey::Output, "game"));
	}
	if (TableLeftToGame(a)) {
		Off(Option(p, {RowKey::Render, "fixed"}), NotWith(RowKey::Source, "pssr"));
	}
	SetRow(p, RowKey::RenderValue, shown && !caps.backend_unavailable && sel != 0 && !TableLeftToGame(a), when);
	SetRow(p, RowKey::Lowest, shown && !caps.backend_unavailable && caps.backend == Backend::Bounds, when);
}

// What QSSR says to a picture of so many lines.
Because SizeTrouble(const Ask& a, int output_h) {
	namespace Qssr   = Upscale::Qssr;
	const auto lines = static_cast<uint32_t>(output_h);
	if (!Qssr::MakesOutput({lines * 16 / 9, lines})) return Because::TooLarge;
	return Qssr::TooFewLines(static_cast<uint32_t>(std::max(a.want.render_h, 0)), lines) ? Because::TooSmall : Because::None;
}
// Why it has no place in the game's frames, as a reason. Where a row for the next start gives it one, it is for that start as well.
std::string NoPlaceNow(const Ask& a, OptionState& o) {
	const auto& caps = a.caps;
	const auto  code = caps.in_frame_place.code;
	if (code == Because::NotHere && caps.pssr_path && !caps.pssr_runs) {
		if (!a.pssr_only && a.want.source != Source::Pssr) return Needs(RowKey::Source, "pssr");
		o.when = When::NextStart;
		return "";
	}
	if (code == Because::NeedsFixed || code == Because::SizeRefused) { // (a picture of 4K has nothing to gain at the last pass)
		const bool fixed = a.want.render.kind == RR::Kind::Fixed || a.want.render.kind == RR::Kind::Scale, smaller = a.want.render_h > 0 && a.want.render_h < Titles::kFullLines;
		// (a size that is in use, and still none it can take here: the next start makes one of it. One that is only staged has to be applied first)
		if (fixed && smaller && (!caps.backend_live || a.want.render_h == caps.render_now_h)) {
			o.when = When::NextStart;
			return "";
		}
		return code == Because::NeedsFixed && !fixed ? Needs(RowKey::Render, "fixed") : "below_render";
	}
	return ReasonOf(caps.in_frame_place);
}
// It lives inside Kyty. Without room for it the system would end Kyty, or programs beside it, and not a helper: so it is off then, before anybody chooses it. That
// passes, so a choice of it stays.
void InFrameOption(const Ask& a, const OptionRoom& room, UpscalerKind u, OptionState& o) {
	const auto& caps = a.caps;
	o.hidden         = !caps.in_frame_on && a.want.upscaler != u; // (chosen, and switched off since: it stays in sight, with the reason)
	if (o.hidden) return Off(o, OptionMissing(RowKey::Upscaler, static_cast<int>(u)));
	if (caps.in_frame_copy.code != Because::None) Off(o, ReasonOf(caps.in_frame_copy));
	if (auto way = NoPlaceNow(a, o); !way.empty()) Off(o, std::move(way));
	if (caps.in_frame_last_pass != 0 && o.when != When::NextStart && !a.disp.hdr) Off(o, "hdr_only");
	if (const auto wrong = SizeTrouble(a, OutputHeight(a, u, a.want.output)); wrong != Because::None) Off(o, ReasonOf({wrong}));
	if (room.NeedMiB(u) < 0) Off(o, ReasonOf({Because::NotMeasured}));
	const auto wait = room.For(u);
	if (!o.ok || o.when == When::NextStart || wait.short_by == 0) return;
	o.ok     = false;
	o.reason = ReasonOf({Because::NoRoom, std::to_string(wait.short_by)});
	if (!wait.way.empty()) o.memory.push_back("memory_fits:" + wait.way);
}
void UpscalerOption(const Ask& a, const OptionRoom& room, UpscalerKind u, OptionState& o) {
	const auto& caps = a.caps;
	if (u == UpscalerKind::Game) {
		// PSSR feeds Kyty's upscalers only (pssrUnlockInstall.h). With pssr_only the next start simply leaves it off. Beside the game's own upscaler it is
		// kept and not used (the run script), so it is in the way only where this start runs on it.
		if (a.pssr && caps.pssr_path && !a.pssr_only && (a.kyty || caps.pssr_runs || caps.picks_upscaler)) Off(o, NotWith(RowKey::Source, "pssr"));
		return;
	}
	if (Upscale::Of(u).server == Upscale::Server::InFrame) {
		SetMiB(o, AddedMiB(a, u, a.want.output, a.want.framegen, a.want.source));
		InFrameOption(a, room, u, o);
		if (o.ok && !caps.in_frame_untested.empty()) o.note = ReasonOf({Because::QssrUntested, caps.in_frame_untested});
		return;
	}
	if (Upscale::Of(u).server == Upscale::Server::Helper && !caps.hlx_missing.empty()) Off(o, caps.hlx_missing);
	// One that is built here comes with the next start, or from Decky, and never during play: HLX DLSS's took PPSA38500 from 31 to 27 fps, and the box to
	// 65 MB of free memory for 25 minutes. It is off only where that start cannot build it either.
	const bool builds = caps.library_missing[static_cast<size_t>(u)] && Upscale::Of(u).comes == Upscale::Library::BuiltHere && caps.built_at_start;
	if (builds) {
		o.when = When::NextStart;
	} else if (caps.library_missing[static_cast<size_t>(u)]) {
		const bool here = Upscale::Of(u).comes == Upscale::Library::BuiltHere && !caps.not_built_why.empty();
		Off(o, here ? caps.not_built_why : OptionMissing(RowKey::Upscaler, static_cast<int>(u)));
	}
	if (a.disp.hdr && caps.sdr_composite_only) Off(o, "sdr_only");
	SetMiB(o, AddedMiB(a, u, a.want.output, a.want.framegen, a.want.source));
	SayWaits(o, "memory_waits", room.For(u));
	// (the one he has now is stopped for it, and does not come back meanwhile)
	if (!o.memory.empty() && a.mem.upscaler != UpscalerKind::Game && a.mem.upscaler != u) o.memory.push_back(std::string("memory_instead:upscaler=") + UpscalerKey(a.mem.upscaler));
	if (caps.profile && caps.profile_untested && o.ok) o.note = "untested";
	if (builds && o.ok) o.note = "setup_at_start";
}
void UpscalerRow(const Ask& a, const OptionRoom& room, Plan& p) {
	const When when = a.pssr_only && !a.caps.pssr_runs ? When::NextStart : When::Apply; // (the PSSR path is opened at start)
	const auto at   = static_cast<size_t>(a.want.upscaler);
	auto&      r    = SetRow(p, RowKey::Upscaler, a.caps.profile || a.pssr_only, when, at < Upscale::kInTheRow ? static_cast<int>(at) : -1);
	for (size_t i = 0; i < r.options.size(); i++) UpscalerOption(a, room, static_cast<UpscalerKind>(i), r.options[i]);
	if (a.pssr_only) Option(p, {RowKey::Upscaler, "game"}).when = When::NextStart; // (nothing else writes the picture there)
	if (a.want.picked && r.selected >= 0) {
		if (auto& o = r.options[static_cast<size_t>(r.selected)]; o.ok && o.note.empty()) o.note = "kyty_pick";
	}
}

// With the game's own upscaler the row stays. PSSR that was chosen before is still shown then, greyed, and says why.
void SourceRow(const Ask& a, Plan& p) {
	const auto& s = a.want;
	SetRow(p, RowKey::Source, a.caps.pssr_path, When::NextStart, a.caps.pssr_path && a.pssr ? 1 : 0);
	if (a.pssr_only && a.kyty) {
		auto& standard = Option(p, {RowKey::Source, "standard"});
		Off(standard, "no_hook");
		standard.unusable.clear(); // (with the game's own upscaler it is what runs)
	}
	auto& o = Option(p, {RowKey::Source, "pssr"});
	// Of frame generation only MAKO FG's own program is in the way (pssrUnlockInstall.h). Its other variants need a profile: without one
	// frame generation has to be off.
	if (MakoChosen(a) && !s.mako_kyty) {
		Off(o, a.pssr_only ? Needs(RowKey::FrameGen, "off") : "not_with_mako_program");
	}
	if (!a.caps.pssr_path) Off(o, "no_hook");
	if (!a.kyty && !a.caps.picks_upscaler) Off(o, NotWith(RowKey::Upscaler, "game"));
	SetMiB(o, AddedMiB(a, s.upscaler, s.output, s.framegen, Source::Pssr));
}

bool FilesThere(const TitleCaps& caps, const FrameGen::Description& d) {
	return !d.own_files || caps.files_there[static_cast<size_t>(d.maker)];
}
// Whether there is a generator that this title can have without a profile.
bool OneNeedsNoProfile(const TitleCaps& caps) {
	return std::any_of(std::begin(FrameGen::kGenerators), std::end(FrameGen::kGenerators),
	                   [&](const auto& d) { return d.maker != FrameGen::Maker::None && !d.needs_profile && FilesThere(caps, d); });
}
// A generator needs its files, and the profile's depth and motion; MAKO FG runs its own program on any title, and LSFG runs on any.
void FrameGenRow(const Ask& a, const OptionRoom& room, Plan& p) {
	const auto& caps   = a.caps;
	const auto& s      = a.want;
	const bool  guides = caps.profile && caps.fg_guides;
	const bool  shown  = guides || OneNeedsNoProfile(caps) || s.framegen != FrameGenMode::Off;
	auto&       r      = SetRow(p, RowKey::FrameGen, shown, When::Apply, static_cast<int>(s.framegen));
	auto&       mako   = Option(p, {RowKey::FrameGen, "mako"});
	auto&       mako_d = Option(p, {RowKey::FrameGen, "mako_dynamic"});
	// MAKO FG's own program shares a semaphore that the device asks for at start only.
	mako.when = mako_d.when = caps.mako_at_start || caps.mako_live ? When::Apply : When::NextStart;
	Option(p, {RowKey::FrameGen, "lsfg"}).when = caps.lsfg_live ? When::Apply : When::NextStart; // (and so does LSFG)
	Option(p, {RowKey::FrameGen, "xefg"}).when = When::Apply;

	if (!caps.mako_dynamic) Off(mako_d, "missing:mako_dynamic");
	for (const auto& m: FrameGen::kModes) {
		if (FilesThere(caps, Of(m.maker)) || (Of(m.maker).needs_profile && !guides)) continue; // (without a profile nobody looked for them: "no_hook", below)
		const bool helper = m.maker == FrameGen::Maker::Helix && !caps.hlx_missing.empty(); // (the upscalers' helper runs it, and says what it lacks)
		Off(r.options[static_cast<size_t>(m.mode)], helper ? caps.hlx_missing : OptionMissing(RowKey::FrameGen, static_cast<int>(m.mode)));
	}
	if (a.on_pssr && !s.mako_kyty) Off(mako, a.pssr_only ? Needs(RowKey::Upscaler, "game") : "not_with_mako_program");
	if (!guides) Off(mako_d, "no_hook");
	if (!s.mako_kyty) Off(mako_d, "not_with_mako_program");
	for (const auto& m: FrameGen::kModes) {
		if (m.mode == FrameGenMode::Off) continue;
		auto&      o     = r.options[static_cast<size_t>(m.mode)];
		const bool needs = Of(m.maker).needs_profile;
		if (needs && !guides) Off(o, "no_hook");
		if (AtTitleCadence(m.mode, caps.fg_dynamic_only) != m.mode) Off(o, "dynamic_only"); // (Changes::SetFrameGen runs it as dynamic)
		SetMiB(o, AddedMiB(a, s.upscaler, s.output, m.mode, s.source));
		SayWaits(o, "memory_waits", room.ForFrameGen(m.mode, caps.framegen_mib[static_cast<size_t>(m.mode)]));
		if (needs && !m.dynamic && caps.profile_untested && o.ok) o.note = "untested"; // (its guides are the profile's)
	}
}

// A size in the game's mode table is written at the start. The upscaler works at the game's last pass, and so at an output of its own, only with one below 4K
// (Titles::LevelsWritten); without one it takes the place of a pass that writes what it always does.
bool PassKeepsItsSize(const TitleCaps& caps, const ImageSettings& s) {
	if (caps.backend != Backend::Mode) return false;
	return !Titles::CanBeSet({static_cast<uint32_t>(RR::ModeTableWidth(s.render_h)), static_cast<uint32_t>(s.render_h)});
}
// The outputs below 4K: with a Kyty upscaler where the title takes them, with the game's own where that was checked (1080: it is told of such a screen).
void OutputRow(const Ask& a, const OptionRoom& room, Plan& p) {
	const auto& caps     = a.caps;
	const auto& s        = a.want;
	const auto  has      = [](const std::vector<int>& list, int h) { return std::find(list.begin(), list.end(), h) != list.end(); };
	const int   titles   = OptionIndex(RowKey::Output, ""); // the title's own size
	const int   asked    = OptionIndex(RowKey::Output, s.output == 0 ? "" : std::to_string(s.output));
	const bool  any_size = !caps.outputs_kyty.empty() || !caps.outputs_game.empty();
	auto&       r        = SetRow(p, RowKey::Output, false, caps.output_live ? When::Live : caps.output_apply && a.kyty ? When::Apply : When::NextStart, asked >= 0 ? asked : titles);
	for (const int h: RR::kReducedOutputs) {
		auto& o = r.options[static_cast<size_t>(OptionIndex(RowKey::Output, std::to_string(h)))];
		const bool kytys = has(caps.outputs_kyty, h), games = has(caps.outputs_game, h);
		if (!kytys && !games) Off(o, "no_hook");
		if (!a.kyty) {
			if (!games) Off(o, NotWith(RowKey::Upscaler, "game"));
			continue;
		}
		if (!kytys) Off(o, Needs(RowKey::Upscaler, "game"));
		if (!s.render_follows && !TakesOutput(caps, h, s.render_h)) Off(o, "below_render");
		if (const auto wrong = Upscale::Of(s.upscaler).server == Upscale::Server::InFrame ? SizeTrouble(a, h) : Because::None; wrong != Because::None) Off(o, ReasonOf({wrong}));
		if (h != caps.ps5_h && PassKeepsItsSize(caps, s)) Off(o, Needs(RowKey::Render, "fixed")); // (ps5_h: what that pass writes)
		SetMiB(o, AddedMiB(a, s.upscaler, h, s.framegen, s.source));
	}
	// (where the size changes in play the upscaler starts again for a larger one)
	for (int i = 0; a.kyty && r.when != When::NextStart && i < OptionCount(RowKey::Output); i++) {
		SayWaits(r.options[static_cast<size_t>(i)], "memory_size", room.For(s.upscaler, std::atoi(OptionValue(RowKey::Output, i))));
	}
	r.visible = any_size || s.output != 0;
}

bool SetByEnv(const Ask& a, RowKey k) {
	return (a.want.env_set & (1u << static_cast<unsigned>(k))) != 0;
}

// The rows whose options are all open whenever the row shows.
// "Game" is of use where one of Kyty's upscalers takes the place of the game's own FSR 3, which was told how much to sharpen. Everywhere else it is what Off is, so
// the menu and the plugin leave it out, and a choice of it (or none) shows as Off.
void SharpenRow(const Ask& a, Plan& p) {
	SetRow(p, RowKey::Sharpen, true, When::Live);
	auto& game = Option(p, {RowKey::Sharpen, "game"});
	if (!a.caps.own_fsr3 || a.on_pssr) Off(game, "no_hook");
	if (!a.kyty) Off(game, NotWith(RowKey::Upscaler, "game"));
	p.Row(RowKey::Sharpen).selected = 1 + std::clamp(a.want.sharpen, game.ok ? -1 : 0, 10);
}

void OpenRows(const Ask& a, Plan& p) {
	const auto& caps     = a.caps;
	const auto& s        = a.want;
	const bool  fixed_2x = IsDouble(s.framegen); // (what the two rows of the pacing are for)
	const struct {
		RowKey row;
		bool   visible;
		When   when;
		int    selected;
	} rows[] = {
	    {RowKey::Despeckle, caps.profile && caps.despeckle_route && a.kyty, When::Live, std::clamp(s.despeckle, 0, 2)},
	    {RowKey::ToneCurve, caps.tone_table, When::Live, s.tone_curve},
	    {RowKey::FpsCap, true, When::Live, CapOption(s.fps_cap)},
	    {RowKey::HlxBackend, caps.profile && caps.hlx_backend_row, When::NextStart, s.hlx_vulkan ? 1 : 0},
	    {RowKey::HelixSize, IsHelix(s.framegen), When::Live, s.helix_full ? 1 : 0},
	    {RowKey::RealDrawAhead, fixed_2x, When::NextStart, s.real_draw_ahead ? 0 : 1},
	    {RowKey::RealPaceLead, fixed_2x, When::NextStart, s.real_pace_lead ? 0 : 1},
	};
	for (const auto& r: rows) SetRow(p, r.row, r.visible, r.when, r.selected);
	if (!a.disp.hdr) Off(Option(p, {RowKey::ToneCurve, "vanilla_plus"}), "hdr_only");
	if (!caps.vulkan_built) {
		auto& vulkan = Option(p, {RowKey::HlxBackend, "vulkan"});
		if (caps.built_at_start) {
			vulkan.note = "setup_at_start";
		} else {
			Off(vulkan, caps.not_built_why.empty() ? "missing:hlx_dlss" : caps.not_built_why);
		}
	}
	if (!caps.helix_full_there) Off(Option(p, {RowKey::HelixSize, "full"}), OptionMissing(RowKey::HelixSize, OptionIndex(RowKey::HelixSize, "full")));
	// (the menu and the plugin leave this one out where it is off, unless it is the chosen one)
	if (!Offers40(a.disp) && !(a.disp.refresh_hz >= 119 && s.fps_cap == kCap40)) Off(Option(p, {RowKey::FpsCap, "40"}), "no_40");
	// Unlocked likewise. Where the screen can do it, what holds it at 60 now is said with it: a change of the player's frees it at once.
	auto& unlocked = Option(p, {RowKey::FpsCap, "unlocked"});
	if (OffersUnlocked(a.disp)) unlocked.note = UnlockedHeldBy(a.disp);
	else if (!(a.disp.unlocked == Unlocked::OwnRate && s.fps_cap == kCapUnlocked)) Off(unlocked, UnlockedHeldBy(a.disp));
}

// Kyty's runtime on FSR 3 optical flow or on the title's motion vectors, or MAKO FG's own program.
void MakoVariantRow(const Ask& a, Plan& p) {
	const auto& caps = a.caps;
	SetRow(p, RowKey::MakoVariant, MakoChosen(a), When::Apply, !a.want.mako_kyty ? 2 : a.want.mako_flow ? 0 : 1);
	if (!(caps.profile && caps.fg_guides)) { // (with either, depth decides which surface is in front)
		Off(Option(p, {RowKey::MakoVariant, "flow"}), "no_hook");
		Off(Option(p, {RowKey::MakoVariant, "game"}), "no_hook");
	}
	auto& program = Option(p, {RowKey::MakoVariant, "program"});
	program.when  = caps.mako_at_start ? When::Apply : When::NextStart; // (the semaphore, as above)
	if (a.on_pssr) Off(program, a.pssr_only ? Needs(RowKey::Upscaler, "game") : NotWith(RowKey::Source, "pssr"));
	if (a.want.framegen == FrameGenMode::MakoDynamic) Off(program, NotWith(RowKey::FrameGen, "mako_dynamic"));
	if (!caps.mako_program) Off(program, OptionMissing(RowKey::MakoVariant, OptionIndex(RowKey::MakoVariant, "program")));
}
// The mask needs Kyty's runtime and a frame without the HUD.
void MakoHudMaskRow(const Ask& a, Plan& p) {
	SetRow(p, RowKey::MakoHudMask, MakoChosen(a), When::NextStart, a.want.mako_hud_mask ? 0 : 1);
	auto& on = Option(p, {RowKey::MakoHudMask, "1"});
	if (!a.want.mako_kyty) Off(on, "not_with_mako_program");
	if (!a.caps.hudless) Off(on, "no_hook");
}

// Hidden until Pro mode starts a game: before that a player can do nothing with it. An env file that sets it still shows it.
void ProModeRow(const Ask& a, Plan& p) {
	const bool env = SetByEnv(a, RowKey::ProMode);
	auto&      r   = SetRow(p, RowKey::ProMode, a.caps.pro_mode_ok || env, When::NextStart, a.want.pro_mode ? 1 : 0);
	if (a.caps.pro_mode_ok) return;
	Off(Option(p, {RowKey::ProMode, "1"}), "pro_unchecked");
	if (!env) r.reason = "pro_unchecked";
}

void EnvRows(const Ask& a, Plan& p) {
	for (int k = 0; k < kRowCount; k++) {
		auto& r = p.Row(static_cast<RowKey>(k));
		if (SetByEnv(a, static_cast<RowKey>(k)) && r.reason.empty()) r.reason = "set_by_env";
	}
}

} // namespace

int UpscalerAddsMiB(const TitleCaps& caps, UpscalerKind upscaler, int render_h, int output_h, bool fit) {
	const int mib = UpscalerMiB(upscaler, render_h, output_h, fit);
	const bool images = mib >= 0 && Upscale::Of(upscaler).server == Upscale::Server::InFrame && caps.in_frame_last_pass != 0;
	return images ? mib + LastPassImagesMiB(render_h > 0 ? render_h : Titles::kFullLines, output_h, caps.in_frame_last_pass) : mib;
}

Plan Resolve(const TitleCaps& caps, const ImageSettings& chosen, const DisplayState& disp, const MemBudget& mem) {
	ImageSettings want = chosen;
	const Ask     a    = AskOf(caps, want, disp, mem);
	if (TableLeftToGame(a)) want.render_h = 0; // (a size that is chosen all the same is not the one it renders at)
	Plan p;
	for (int k = 0; k < kRowCount; k++) p.rows[static_cast<size_t>(k)].options.resize(static_cast<size_t>(OptionCount(static_cast<RowKey>(k))));
	RenderRows(a, p);
	const OptionRoom room(caps, want, mem, p.Row(RowKey::Render));
	Totals(a, room, p);
	UpscalerRow(a, room, p);
	SourceRow(a, p);
	FrameGenRow(a, room, p);
	OutputRow(a, room, p);
	SharpenRow(a, p);
	OpenRows(a, p);
	MakoVariantRow(a, p);
	MakoHudMaskRow(a, p);
	ProModeRow(a, p);
	EnvRows(a, p); // (last: a row's own reason stays)
	return p;
}

} // namespace Picture::Control
