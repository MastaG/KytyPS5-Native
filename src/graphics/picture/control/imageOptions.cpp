#include "graphics/picture/control/imageOptions.h"

#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/optionRoom.h"
#include "graphics/picture/titles/renderSize.h"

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
	bool                 on_pssr;   // and it can run: the title has the path, and a Kyty upscaler works on it
};
Ask AskOf(const TitleCaps& caps, const ImageSettings& want, const DisplayState& disp, const MemBudget& mem) {
	const bool kyty      = want.upscaler != UpscalerKind::Game;
	const bool pssr_only = caps.PssrOnly();
	const bool pssr      = want.source == Source::Pssr || (pssr_only && kyty);
	return {caps, want, disp, mem, kyty, pssr_only, pssr, pssr && caps.pssr_path && kyty};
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
	if (!o.ok) return; // the first reason found is the one shown
	o.ok     = false;
	o.reason = std::move(reason);
}

// ---- size and memory ----
// The height of the upscaled picture, by the rule of the run (Choices::LinesWith). A size the title does not take changes nothing: the title's stays,
// or the one the engine writes at now where the row works during play.
int OutputHeight(const Ask& a, UpscalerKind u, int output) {
	const bool kyty = u != UpscalerKind::Game;
	if (kyty && a.caps.pass_output_h > 0) return a.caps.pass_output_h;
	const int  now  = kyty && output == 1080 && a.caps.output_live && a.caps.output_now > 0 ? a.caps.output_now : a.caps.output_h;
	return Titles::TargetLines(kyty, output, now);
}

struct Added { // MiB Kyty adds to the game's memory
	int  upscaler = 0, framegen = 0, source = 0;
	bool partial  = false; // a part is not measured
	[[nodiscard]] int Total() const { return upscaler + framegen + source; }
};
Added AddedMiB(const Ask& a, UpscalerKind u, int output, FrameGenMode fg, Source src) {
	Added m;
	if (u != UpscalerKind::Game && (a.caps.profile || a.pssr_only)) {
		const int mib = UpscalerMiB(u, a.want.render_h, OutputHeight(a, u, output), a.want.fit);
		m.upscaler    = std::max(mib, 0);
		m.partial     = mib < 0;
	}
	const int own = a.caps.framegen_mib[static_cast<size_t>(fg)];
	m.framegen    = std::max(own, 0);
	m.partial     = m.partial || own < 0;
	m.source   = (src == Source::Pssr || a.pssr_only) && a.caps.pssr_path && u != UpscalerKind::Game ? Catalog::kPssrMiB : 0;
	return m;
}
// Shows what the option adds. Nothing where a part is not measured.
void SetMiB(OptionState& o, const Added& m) {
	if (!m.partial) o.mib = m.Total();
}
// An upscaler, by itself: frame generation gives way to it (memory/order.h). One that has no room now can be chosen for the next start where a size makes room for
// it, chosen already or not; the player reads which. Where that size works at once it is off until he has chosen it: then it fits now.
void JudgeUpscaler(OptionState& o, const OptionRoom::Answer& room) {
	using From = OptionRoom::From;
	if (!o.ok || o.when == When::NextStart || room.from == From::Now) return;
	const std::string short_by = "+" + std::to_string(room.short_by), lines = std::to_string(room.at.output_h);
	if (room.from == From::Never) return Off(o, "memory:" + short_by);
	const std::string why = room.from == From::NextStart ? "memory_next:" + lines : "memory_fits:" + short_by + "@" + lines + ":" + room.way;
	if (room.way_now) return Off(o, why);
	o.when   = When::NextStart;
	o.memory = why;
}
void Totals(const Ask& a, const OptionRoom& room, Plan& p) {
	const Added now  = AddedMiB(a, a.want.upscaler, a.want.output, a.want.framegen, a.want.source);
	const int   need = room.NeedMiB(a.want.upscaler, room.For(a.want.upscaler).at);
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
// Render resolution, its value, and Lowest.
void RenderRows(const Ask& a, Plan& p) {
	const auto& caps = a.caps;
	// Without a backend, preset patches still give Fixed heights from the next start.
	const bool presets = caps.backend == Backend::None && caps.preset_rows;
	const bool shown   = caps.backend != Backend::None || presets;
	// PSSR takes its render size at start (pssrUnlockInstall.h writes the scale before the game runs), unless the live scale works on it.
	const When     when = caps.backend_live && !(a.on_pssr && !caps.pssr_live) ? When::Apply : When::NextStart;
	const RR::Kind kind = a.want.render.kind;
	const int      sel  = kind == RR::Kind::Scale ? 1 : kind == RR::Kind::Fixed ? 2 : 0;
	auto&          r    = SetRow(p, RowKey::Render, shown, when, sel);
	if (caps.backend_unavailable) r.reason = "other_version";
	if (caps.backend == Backend::Tier || presets) Off(Option(p, {RowKey::Render, "scale"}), "no_hook"); // (Fixed only)
	// The level table is the 4K output's: at another output the game's own choice stays (titles/resolutionTable.h).
	if (caps.backend == Backend::Table && caps.output_h != 2160) {
		Off(Option(p, {RowKey::Render, "scale"}), Needs(RowKey::Output, "game"));
		Off(Option(p, {RowKey::Render, "fixed"}), Needs(RowKey::Output, "game"));
	}
	SetRow(p, RowKey::RenderValue, shown && !caps.backend_unavailable && sel != 0, when);
	SetRow(p, RowKey::Lowest, shown && !caps.backend_unavailable && caps.backend == Backend::Bounds, when);
}

void UpscalerOption(const Ask& a, const OptionRoom& room, UpscalerKind u, OptionState& o) {
	const auto& caps = a.caps;
	if (u == UpscalerKind::Game) {
		// PSSR feeds Kyty's upscalers only (pssrUnlockInstall.h). With pssr_only the next start simply leaves it off.
		if (a.pssr && caps.pssr_path && !a.pssr_only) Off(o, NotWith(RowKey::Source, "pssr"));
		return;
	}
	if (Upscale::Of(u).server == Upscale::Server::Helper && !caps.hlx_missing.empty()) Off(o, caps.hlx_missing);
	// One that is built here is off until that is done, at a start or from Decky and never during play: HLX DLSS's took PPSA38500 from 31 to 27 fps, and
	// the box to 65 MB of free memory for 25 minutes.
	if (caps.library_missing[static_cast<size_t>(u)]) Off(o, OptionMissing(RowKey::Upscaler, static_cast<int>(u)));
	if (a.disp.hdr && caps.sdr_composite_only) Off(o, "sdr_only");
	SetMiB(o, AddedMiB(a, u, a.want.output, a.want.framegen, a.want.source));
	JudgeUpscaler(o, room.For(u));
	if (caps.profile && caps.profile_untested && o.ok) o.note = "untested";
}
void UpscalerRow(const Ask& a, const OptionRoom& room, Plan& p) {
	const When when = a.pssr_only ? When::NextStart : When::Apply; // (the PSSR path is opened at start)
	auto&      r    = SetRow(p, RowKey::Upscaler, a.caps.profile || a.pssr_only, when, static_cast<int>(a.want.upscaler));
	for (size_t i = 0; i < r.options.size(); i++) UpscalerOption(a, room, static_cast<UpscalerKind>(i), r.options[i]);
}

// With the game's own upscaler the row stays, on Standard, and PSSR says why it is greyed.
void SourceRow(const Ask& a, Plan& p) {
	const auto& s = a.want;
	SetRow(p, RowKey::Source, a.caps.pssr_path, When::NextStart, a.on_pssr ? 1 : 0);
	if (a.pssr_only && a.kyty) Off(Option(p, {RowKey::Source, "standard"}), "no_hook");
	auto& o = Option(p, {RowKey::Source, "pssr"});
	// Of frame generation only MAKO FG's own program is in the way (pssrUnlockInstall.h). Its other variants need a profile: without one
	// frame generation has to be off.
	if (MakoChosen(a) && !s.mako_kyty) {
		Off(o, a.pssr_only ? Needs(RowKey::FrameGen, "off") : "not_with_mako_program");
	}
	if (s.output == 1080) Off(o, Needs(RowKey::Output, "game"));
	if (!a.caps.pssr_path) Off(o, "no_hook");
	if (!a.kyty) Off(o, NotWith(RowKey::Upscaler, "game"));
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
// A generator needs its files, and the profile's depth and motion; MAKO FG runs its own program on any title.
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

	if (!caps.mako_dynamic) Off(mako_d, "missing:mako_dynamic");
	for (const auto& m: FrameGen::kModes) {
		if (!FilesThere(caps, Of(m.maker))) Off(r.options[static_cast<size_t>(m.mode)], OptionMissing(RowKey::FrameGen, static_cast<int>(m.mode)));
	}
	if (a.on_pssr && !s.mako_kyty) Off(mako, a.pssr_only ? Needs(RowKey::Upscaler, "game") : "not_with_mako_program");
	if (!guides) Off(mako_d, "no_hook");
	if (!s.mako_kyty) Off(mako_d, "not_with_mako_program");
	// It runs beside the upscaler chosen, or beside the one that runs until the next start.
	const auto beside   = room.For(s.upscaler).from == OptionRoom::From::Now ? s.upscaler : a.mem.upscaler;
	const int  upscaler = room.NeedMiB(beside, room.Now());
	for (const auto& m: FrameGen::kModes) {
		if (m.mode == FrameGenMode::Off) continue;
		auto&      o     = r.options[static_cast<size_t>(m.mode)];
		const bool needs = Of(m.maker).needs_profile;
		if (needs && !guides) Off(o, "no_hook");
		if (AtTitleCadence(m.mode, caps.fg_dynamic_only) != m.mode) Off(o, "dynamic_only"); // (Changes::SetFrameGen runs it as dynamic)
		SetMiB(o, AddedMiB(a, s.upscaler, s.output, m.mode, s.source));
		const int own      = caps.framegen_mib[static_cast<size_t>(m.mode)];
		const int short_by = room.ShortBy(beside, upscaler < 0 || own < 0 ? -1 : upscaler + own);
		const bool runs    = m.mode == a.mem.framegen && beside == a.mem.upscaler; // (what runs has its memory)
		if (o.ok && short_by > 0 && !runs && o.when != When::NextStart) o.memory = "memory_waits:+" + std::to_string(short_by);
		if (needs && !m.dynamic && caps.profile_untested && o.ok) o.note = "untested"; // (its guides are the profile's)
	}
}

// 1800 and 1440 with a Kyty upscaler where the title takes them, 1080 with the game's own where that was checked.
void OutputRow(const Ask& a, const OptionRoom& room, Plan& p) {
	const auto& caps     = a.caps;
	const auto& s        = a.want;
	const auto  has      = [](const std::vector<int>& list, int h) { return std::find(list.begin(), list.end(), h) != list.end(); };
	const int   titles   = OptionIndex(RowKey::Output, ""); // the title's own size
	const int   asked    = OptionIndex(RowKey::Output, s.output == 0 ? "" : std::to_string(s.output));
	const bool  any_size = !caps.outputs_kyty.empty() || !caps.outputs_game.empty();
	auto&       r        = SetRow(p, RowKey::Output, false, caps.output_live ? When::Live : When::NextStart, asked >= 0 ? asked : titles);
	for (const auto& [h, name]: {std::pair {1800, Named {RowKey::Output, "1800"}}, std::pair {1440, Named {RowKey::Output, "1440"}}}) {
		auto& o = Option(p, name);
		if (!has(caps.outputs_kyty, h)) Off(o, "no_hook");
		if (a.kyty && !TakesOutput(caps, h, s.render_h)) Off(o, "below_render");
		if (!a.kyty) Off(o, NotWith(RowKey::Upscaler, "game"));
		if (!a.kyty) continue;
		SetMiB(o, AddedMiB(a, s.upscaler, h, s.framegen, s.source));
	}
	// Where the size changes at once the upscaler that runs starts again for it, at 4K too.
	if (r.when == When::Live && s.upscaler == a.mem.upscaler && a.kyty) {
		for (const char* size: {"", "1800", "1440"}) {
			const int h = std::atoi(size);
			if (h == s.output) continue;
			const int short_by = room.ShortBy(s.upscaler, room.NeedMiB(s.upscaler, {a.mem.render_h, h > 0 ? h : caps.output_h, a.mem.fit}));
			if (short_by > 0) Off(r.options[static_cast<size_t>(OptionIndex(RowKey::Output, size))], "memory:+" + std::to_string(short_by));
		}
	}
	auto& o1080 = Option(p, {RowKey::Output, "1080"});
	if (a.kyty) Off(o1080, Needs(RowKey::Upscaler, "game"));
	if (!has(caps.outputs_game, 1080)) Off(o1080, any_size ? "untested" : "no_hook");
	r.visible = any_size || s.output != 0;
}

bool SetByEnv(const Ask& a, RowKey k) {
	return (a.want.env_set & (1u << static_cast<unsigned>(k))) != 0;
}

// The rows whose options are all open whenever the row shows.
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
	    {RowKey::Sharpen, true, When::Live, 1 + std::clamp(s.sharpen, -1, 10)},
	    {RowKey::Despeckle, caps.profile && caps.despeckle_route && a.kyty, When::Live, std::clamp(s.despeckle, 0, 2)},
	    {RowKey::FpsCap, true, When::Live, 1 + std::clamp(s.fps_cap, -1, 2)},
	    {RowKey::HlxBackend, caps.profile && caps.hlx_backend_row, When::NextStart, s.hlx_vulkan ? 1 : 0},
	    {RowKey::Fit, caps.profile, When::NextStart, s.fit ? 1 : 0},
	    {RowKey::RealDrawAhead, fixed_2x, When::NextStart, s.real_draw_ahead ? 0 : 1},
	    {RowKey::RealPaceLead, fixed_2x, When::NextStart, s.real_pace_lead ? 0 : 1},
	};
	for (const auto& r: rows) SetRow(p, r.row, r.visible, r.when, r.selected);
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

Plan Resolve(const TitleCaps& caps, const ImageSettings& want, const DisplayState& disp, const MemBudget& mem) {
	const Ask a = AskOf(caps, want, disp, mem);
	Plan      p;
	for (int k = 0; k < kRowCount; k++) p.rows[static_cast<size_t>(k)].options.resize(static_cast<size_t>(OptionCount(static_cast<RowKey>(k))));
	RenderRows(a, p);
	const OptionRoom room(caps, want, mem, a.pssr && caps.pssr_path, p.Row(RowKey::Render));
	Totals(a, room, p);
	UpscalerRow(a, room, p);
	SourceRow(a, p);
	FrameGenRow(a, room, p);
	OutputRow(a, room, p);
	OpenRows(a, p);
	MakoVariantRow(a, p);
	MakoHudMaskRow(a, p);
	ProModeRow(a, p);
	EnvRows(a, p); // (last: a row's own reason stays)
	return p;
}

} // namespace Picture::Control
