#include "graphics/picture/control/imageOptions.h"

#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/optionCosts.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace Picture::Control {

namespace C = Catalog;
namespace RR = RenderResolution;

namespace {

std::string Code(const char* kind, RowKey row, const char* value) {
	return std::string(kind) + ":" + RowName(row) + "=" + value;
}

bool Has(const std::vector<int>& list, int v) {
	return std::find(list.begin(), list.end(), v) != list.end();
}

// The option of `row` whose value is `value`, its state (created on demand by Resolve).
OptionState& Opt(RowPlan& r, RowKey row, const char* value) {
	const int i = OptionIndex(row, value);
	static OptionState none;
	return i >= 0 && i < static_cast<int>(r.options.size()) ? r.options[static_cast<size_t>(i)] : none;
}

void Off(OptionState& o, std::string reason) {
	if (o.ok) { // the first reason found is the one shown
		o.ok     = false;
		o.reason = std::move(reason);
	}
}

} // namespace

Plan Resolve(const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp, const MemBudget& mem) {
	Plan p;
	p.budget_mib = mem.budget_mib;
	for (int k = 0; k < kRowCount; k++) {
		auto& r = p.rows[static_cast<size_t>(k)];
		r.options.resize(static_cast<size_t>(OptionCount(static_cast<RowKey>(k))));
	}
	const bool kyty   = s.upscaler != Upscaler::Game;
	// A title with a PSSR route and no upscaler profile (PPSA07631): Kyty's upscalers run only on the route, so a Kyty
	// upscaler means PSSR (the run script exports the route for it; the Source row shows it, Standard greyed).
	const bool pssr_only = caps.pssr_path && !caps.profile;
	const bool pssr      = s.source == Source::Pssr || (pssr_only && kyty);
	// The upscaled image: the output row's height with a Kyty upscaler (nativeUpscaler.cpp TargetHeight), else the title's.
	// (a size the title does not take: nothing changes, so the title's, or the one the engine writes at now where the row is live)
	const auto out_of = [&](Upscaler u, int output) {
		if (u != Upscaler::Game && (output == 1800 || output == 1440)) return output;
		return u != Upscaler::Game && output == 1080 && caps.output_live && caps.output_now > 0 ? caps.output_now : caps.output_h;
	};
	p.output_h        = out_of(s.upscaler, s.output);

	// What Kyty adds for a set of choices: the upscaler's footprint, frame generation, the PSSR route.
	struct Add {
		int  upscaler = 0, framegen = 0, source = 0;
		bool partial  = false;
		[[nodiscard]] int Total() const { return upscaler + framegen + source; }
	};
	const auto adds = [&](Upscaler u, int output, FrameGen fg, Source src) {
		Add a;
		if (u != Upscaler::Game && (caps.profile || pssr_only)) {
			const int m = UpscalerMiB(u, s.render_h, out_of(u, output), s.fit);
			a.upscaler  = std::max(m, 0);
			a.partial   = a.partial || m < 0;
		}
		a.framegen = fg == FrameGen::Fsr3 || fg == FrameGen::Fsr3Dynamic                                 ? C::kFrameGenFsr3MiB
		             : fg == FrameGen::Mako || fg == FrameGen::MakoDynamic ? C::kFrameGenMakoMiB // (dynamic: the same history and guides)
		                                                                   : 0;
		a.source   = (src == Source::Pssr || pssr_only) && caps.pssr_path && u != Upscaler::Game ? C::kPssrMiB : 0;
		return a;
	};
	const Add now  = adds(s.upscaler, s.output, s.framegen, s.source);
	p.upscaler_mib = now.upscaler;
	p.framegen_mib = now.framegen;
	p.source_mib   = now.source;
	p.kyty_mib     = now.Total();
	p.mib_partial  = now.partial;
	// An option whose additions would not fit the title's budget (only where Kyty knows one; HlxNeedMiB's guard at
	// switching time stays the engine's).
	const auto memory = [&](OptionState& o, const Add& a) {
		o.mib = a.Total();
		if (mem.budget_mib >= 0 && a.Total() > mem.budget_mib) Off(o, "memory:+" + std::to_string(a.Total() - mem.budget_mib));
	};

	// -- Render resolution, its value, Lowest: a title with a render-size backend (gameMenu.cpp RrWhich) --
	{
		auto&      r     = p.Row(RowKey::Render);
		// A title whose render size comes only from its preset patches at start (no backend, e.g. one turned off in the
		// env file): Game / Fixed at the presets' heights, from the next start, so no render-size choice is lost (G15).
		const bool presets = caps.backend == Backend::None && caps.preset_rows;
		const bool shown   = caps.backend != Backend::None || presets;
		// Live where the backend changes the size during play (staged until Apply in the menu); the PSSR route takes
		// its render size at start (pssrUnlockInstall.h: the scale is written before guest entry), unless the live
		// render scale runs on it (KYTY_PSSR_LIVE, on by default; =0 turns it off).
		const When when = caps.backend_live && !(pssr && caps.pssr_path && kyty && !caps.pssr_live) ? When::Apply : When::NextStart;
		r.visible       = shown;
		r.when          = when;
		if (caps.backend_unavailable) r.reason = "other_version";
		const RR::Kind kind = s.render.kind == RR::Kind::Default ? RR::Kind::Game : s.render.kind;
		r.selected          = kind == RR::Kind::Scale ? 1 : kind == RR::Kind::Fixed ? 2 : 0;
		for (auto& o: r.options) o.when = when;
		if (caps.backend == Backend::Tier || presets) Off(Opt(r, RowKey::Render, "scale"), "no_hook"); // (Fixed only)
		// The level table is the 4K output's: another output keeps the game's choice (nativeUpscaler.cpp ApplyLevel; G47 B9)
		if (caps.backend == Backend::Table && caps.output_h != 2160) {
			for (const char* k: {"scale", "fixed"}) Off(Opt(r, RowKey::Render, k), Code("needs", RowKey::Output, "game"));
		}
		auto& v   = p.Row(RowKey::RenderValue);
		v.visible = shown && !caps.backend_unavailable && kind != RR::Kind::Game;
		v.when    = when;
		auto& l   = p.Row(RowKey::Lowest);
		l.visible = shown && !caps.backend_unavailable && caps.backend == Backend::Bounds;
		l.when    = when;
	}

	// -- Upscaler: a title with a verified profile (nativeUpscaler.cpp TitleSupported) --
	{
		auto& r    = p.Row(RowKey::Upscaler);
		r.visible  = caps.profile || pssr_only;
		r.when     = pssr_only ? When::NextStart : When::Apply; // (the route installs at start)
		r.selected = static_cast<int>(s.upscaler);
		for (int i = 0; i < static_cast<int>(Upscaler::Count); i++) {
			const auto u = static_cast<Upscaler>(i);
			auto&      o = r.options[static_cast<size_t>(i)];
			o.when       = r.when;
			const bool hlx = u == Upscaler::Fsr4Lite || u == Upscaler::Fsr4Full || u == Upscaler::Dlss;
			if (hlx && !caps.hlx_missing.empty()) Off(o, caps.hlx_missing); // (the run script's hlx_setup: G47 A1)
			if (u == Upscaler::Fsr4Full && !caps.hlx_full) Off(o, "missing:hlx_full"); // (UpscalerAvailable)
			// HLX DLSS is built on each PC (kytyps5-setup-helix-dlss.sh): not during play, where it took PPSA38500 from 31 to
			// 27 fps and the box to 65 MB free for 25+ minutes (gaps.md G65), but before a game: the Decky plugin's Setup
			// tab, --setup-helix-dlss, or the run script at the next start.
			if (u == Upscaler::Dlss && !caps.hlx_dlss) Off(o, "missing:hlx_dlss");
			// HDR with a composite route that has no HDR pass: the title's own composite keeps its scene (G47 A2)
			if (u != Upscaler::Game && disp.hdr && caps.sdr_composite_only) Off(o, "sdr_only");
			// The PSSR route serves Kyty's upscalers only (pssrUnlockInstall.h): the game's own leaves nothing to take it.
			// (pssr_only: Standard is greyed there; without a Kyty upscaler the next start leaves the route off)
			if (u == Upscaler::Game && pssr && caps.pssr_path && !pssr_only) Off(o, Code("not_with", RowKey::Source, "pssr"));
			if (u != Upscaler::Game) memory(o, adds(u, s.output, s.framegen, s.source));
			// A profile shipped for another region's copy without a check there: usable, marked (gaps.md G18, G29).
			if (u != Upscaler::Game && caps.profile && caps.profile_untested && o.ok) o.note = "untested";
		}
	}

	// -- Image source: a PSSR path (hidden without one). The route feeds a Kyty upscaler: with the game's own the row
	//    stays, on Standard, with PSSR greyed and the reason (the owner's choice, 2026-12-21: shown, not hidden) --
	{
		auto& r    = p.Row(RowKey::Source);
		r.visible  = caps.pssr_path;
		r.when     = When::NextStart;
		r.selected = pssr && kyty ? 1 : 0;
		for (auto& o: r.options) o.when = When::NextStart;
		if (pssr_only && kyty) Off(r.options[0], "no_hook"); // (Standard: no upscaler profile, nothing else to feed the upscaler)
		auto& o = Opt(r, RowKey::Source, "pssr");
		// pssrUnlockInstall.h: frame generation off, FSR 3 (fixed, dynamic or automatic), or MAKO FG with Kyty's
		// runtime; no output size.
		// (only MAKO FG's own program is in the way; pssr_only: Kyty's variants need a profile, so frame generation goes)
		if ((s.framegen == FrameGen::Mako || s.framegen == FrameGen::MakoDynamic) && !s.mako_kyty) {
			Off(o, pssr_only ? Code("needs", RowKey::FrameGen, "off") : std::string("not_with_mako_program"));
		}
		if (s.output == 1080) Off(o, Code("needs", RowKey::Output, "game")); // (1800 / 1440: the route's HLX output)
		if (!caps.pssr_path) Off(o, "no_hook");
		if (!kyty) Off(o, Code("not_with", RowKey::Upscaler, "game"));
		memory(o, adds(s.upscaler, s.output, s.framegen, Source::Pssr));
	}

	// -- Sharpening: every title (the upscaler's own with a Kyty upscaler, CAS otherwise), live --
	{
		auto& r    = p.Row(RowKey::Sharpen);
		r.visible  = true;
		r.when     = When::Live;
		r.selected = s.sharpen < 0 ? 0 : s.sharpen == 0 ? 1 : 1 + std::min(s.sharpen, 10);
	}

	// -- Despeckle: the composite route's clean-up, with an upscaler other than the game's (DespeckleApplies) --
	{
		auto& r    = p.Row(RowKey::Despeckle);
		r.visible  = caps.profile && caps.despeckle_route && kyty;
		r.when     = When::Live;
		r.selected = std::clamp(s.despeckle, 0, 2);
	}

	// -- Frame generation: FSR 3 needs the profile's guides; MAKO FG needs its package, any title (makoFrameGen.h) --
	{
		auto&      r    = p.Row(RowKey::FrameGen);
		const bool fsr3 = caps.profile && caps.fg_guides;
		r.visible       = fsr3 || caps.mako_package || s.framegen != FrameGen::Off;
		r.when          = When::Apply;
		r.selected      = static_cast<int>(s.framegen);
		auto& off       = Opt(r, RowKey::FrameGen, "off");
		auto& f3        = Opt(r, RowKey::FrameGen, "fsr3");
		auto& dyn       = Opt(r, RowKey::FrameGen, "fsr3_dynamic");
		auto& mk        = Opt(r, RowKey::FrameGen, "mako");
		auto& md        = Opt(r, RowKey::FrameGen, "mako_dynamic");
		off.when        = When::Apply;
		// FSR 3 and MAKO FG switch during play both ways (gaps.md G67): the presenter frees one before it builds the other
		// (swapchain.cpp TryFrameGen). MAKO FG's own program (KYTY_MAKO_FG_HOST) shares a semaphore the device asks for at
		// start only: with it, MAKO from the next start unless it was chosen at start.
		f3.when  = When::Apply;
		dyn.when = f3.when;
		mk.when  = caps.mako_at_start || caps.mako_live ? When::Apply : When::NextStart;
		md.when  = mk.when;
		if (!fsr3) Off(f3, "no_hook");
		if (!fsr3) Off(dyn, "no_hook");
		// A profile that takes the dynamic mode only runs 2x as dynamic (nativeUpscaler.cpp SetFrameGen; G37, G47 C9)
		if (caps.fg_dynamic_only) Off(f3, "dynamic_only");
		if (!caps.mako_package) Off(mk, "missing:mako_package");
		if (pssr && caps.pssr_path && kyty && !s.mako_kyty) {
			Off(mk, pssr_only ? Code("needs", RowKey::Upscaler, "game") : std::string("not_with_mako_program"));
		}
		// MAKO FG at the dynamic cadence (gaps.md G52): Kyty's runtime (which reads the profile's motion vectors), in a
		// build that has it.
		if (!caps.mako_dynamic) Off(md, "missing:mako_dynamic");
		if (!caps.mako_package) Off(md, "missing:mako_package");
		if (!fsr3) Off(md, "no_hook");
		if (!s.mako_kyty) Off(md, "not_with_mako_program");
		memory(f3, adds(s.upscaler, s.output, FrameGen::Fsr3, s.source));
		memory(dyn, adds(s.upscaler, s.output, FrameGen::Fsr3Dynamic, s.source));
		if (fsr3 && caps.profile_untested && f3.ok) f3.note = "untested"; // (the profile's guides, as the upscalers)
		memory(mk, adds(s.upscaler, s.output, FrameGen::Mako, s.source));
		memory(md, adds(s.upscaler, s.output, FrameGen::MakoDynamic, s.source));
	}

	// -- Output: 1800 / 1440 with a Kyty upscaler where the title takes them; 1080 with the game's own where checked
	//    (run script KYTY_MENU_OUTPUT_HLX / _GAME, nativeUpscaler.cpp TargetHeight; on the PSSR route its HLX output) --
	{
		auto& r    = p.Row(RowKey::Output);
		// (the options run from the lowest to the screen's size, like Scale; "" is the last. Live where the engine
		//  takes the target itself, loader/renderDrsBounds.)
		const int  none = OptionIndex(RowKey::Output, "");
		const When when = caps.output_live ? When::Live : When::NextStart;
		r.when          = when;
		r.selected      = OptionIndex(RowKey::Output, s.output == 0 ? "" : std::to_string(s.output));
		if (r.selected < 0) r.selected = std::max(none, 0);
		for (auto& o: r.options) o.when = when;
		for (const int h: {1800, 1440}) {
			auto& o = Opt(r, RowKey::Output, std::to_string(h).c_str());
			if (!Has(caps.outputs_kyty, h)) Off(o, "no_hook");
			// HLX keeps 4K for an output below the render size (nativeUpscaler.cpp TargetHeight: hlx_output_kept; G47 B8)
			if (kyty && s.render_h > h && !caps.output_caps_render) Off(o, "below_render");
			if (!kyty) Off(o, Code("not_with", RowKey::Upscaler, "game"));
			if (kyty) memory(o, adds(s.upscaler, h, s.framegen, s.source));
		}
		auto& o1080 = Opt(r, RowKey::Output, "1080");
		if (kyty) Off(o1080, Code("needs", RowKey::Upscaler, "game"));
		if (!Has(caps.outputs_game, 1080)) Off(o1080, caps.outputs_kyty.empty() && caps.outputs_game.empty() ? "no_hook" : "untested");
		bool any = s.output != 0;
		for (size_t i = 0; i < r.options.size(); i++) any = any || (static_cast<int>(i) != none && r.options[i].ok);
		r.visible = any || !caps.outputs_kyty.empty() || !caps.outputs_game.empty();
	}

	// -- Frame rate cap: every title, live (videoOut's flip rate override) --
	{
		auto& r    = p.Row(RowKey::FpsCap);
		r.visible  = true;
		r.when     = When::Live;
		r.selected = s.fps_cap < 0 ? 0 : 1 + std::min(s.fps_cap, 2);
	}

	// -- Advanced: the HLX DLSS backend (a helper with the Vulkan route), the upscaler memory fit (a profile) --
	{
		auto& r    = p.Row(RowKey::HlxBackend);
		r.visible  = caps.profile && caps.hlx_backend_row;
		r.when     = When::NextStart;
		r.selected = s.hlx_vulkan ? 1 : 0;
		for (auto& o: r.options) o.when = When::NextStart;
		auto& f    = p.Row(RowKey::Fit);
		f.visible  = caps.profile;
		f.when     = When::NextStart;
		f.selected = s.fit ? 1 : 0;
		for (auto& o: f.options) o.when = When::NextStart;
	}

	// -- Advanced, MAKO FG: with MAKO FG chosen (its default combination: Kyty's runtime, draw-ahead, HUD mask, pacing
	//    lead; makoRuntime.cpp, swapchain.cpp). Kyty's runtime needs the profile's motion vectors; the HUD mask needs it
	//    and a HUD-less frame. Next start (each is read once). --
	{
		const bool mako = s.framegen == FrameGen::Mako || s.framegen == FrameGen::MakoDynamic;
		const bool dyn  = s.framegen == FrameGen::MakoDynamic; // (draw-ahead and the pacing lead are 2x's pacing: not shown)
		const auto row  = [&](RowKey k, bool on) -> RowPlan& {
            auto& r    = p.Row(k);
            r.visible  = mako;
            r.when     = When::NextStart;
            r.selected = on ? 0 : 1;
            for (auto& o: r.options) o.when = When::NextStart;
            return r;
		};
		// The variant row (makoVariant.h): Kyty's runtime on FSR 3 optical flow or on the title's motion vectors (both need
		// the profile's guides: depth orders surfaces with either), or MAKO FG's own program where it is on this PC.
		auto& va    = row(RowKey::MakoVariant, true);
		va.selected = !s.mako_kyty ? 2 : s.mako_flow ? 0 : 1;
		if (!(caps.profile && caps.fg_guides)) {
			Off(Opt(va, RowKey::MakoVariant, "flow"), "no_hook");
			Off(Opt(va, RowKey::MakoVariant, "game"), "no_hook");
		}
		auto& prog = Opt(va, RowKey::MakoVariant, "program");
		if (pssr && caps.pssr_path && kyty) Off(prog, pssr_only ? Code("needs", RowKey::Upscaler, "game") : Code("not_with", RowKey::Source, "pssr"));
		if (dyn) Off(prog, Code("not_with", RowKey::FrameGen, "mako_dynamic"));
		if (!caps.mako_program) Off(prog, "missing:mako_program");
		// During play (the presenter makes a new generator: makoVariant.h). The program shares a semaphore the device asks
		// for at start only (vulkanWindow.cpp): during play where MAKO FG was chosen at start, else from the next start.
		va.when                                  = When::Apply;
		Opt(va, RowKey::MakoVariant, "flow").when = When::Apply;
		Opt(va, RowKey::MakoVariant, "game").when = When::Apply;
		prog.when                                = caps.mako_at_start ? When::Apply : When::NextStart;
		row(RowKey::MakoDrawAhead, s.mako_draw_ahead).visible = mako && !dyn;
		auto& hud = row(RowKey::MakoHudMask, s.mako_hud_mask);
		if (!s.mako_kyty) Off(Opt(hud, RowKey::MakoHudMask, "1"), "not_with_mako_program");
		if (!caps.hudless) Off(Opt(hud, RowKey::MakoHudMask, "1"), "no_hook");
		row(RowKey::MakoPaceLead, s.mako_pace_lead).visible = mako && !dyn;
	}

	// -- Advanced, Pro console mode (KYTYPS5_TRINITY, the run script's --trinity; next start): shown once Pro mode
	//    starts a game on the native path (gaps.md G28), or where the env file sets it; until then a player can do nothing
	//    with it. A menu-file line is not read by the run script. --
	{
		auto& r    = p.Row(RowKey::ProMode);
		r.visible  = caps.pro_mode_ok || (s.env_set & (1u << static_cast<unsigned>(RowKey::ProMode))) != 0;
		r.when     = When::NextStart;
		r.selected = s.pro_mode ? 1 : 0;
		for (auto& o: r.options) o.when = When::NextStart;
		if (!caps.pro_mode_ok) {
			Off(Opt(r, RowKey::ProMode, "1"), "pro_unchecked");
			if ((s.env_set & (1u << static_cast<unsigned>(RowKey::ProMode))) == 0) r.reason = "pro_unchecked";
		}
	}

	// A row the env file sets: greyed, the env file wins at every start.
	for (int k = 0; k < kRowCount; k++) {
		if ((s.env_set & (1u << static_cast<unsigned>(k))) != 0 && p.rows[static_cast<size_t>(k)].reason.empty()) {
			p.rows[static_cast<size_t>(k)].reason = "set_by_env";
		}
	}
	(void)disp; // (no option depends on SDR / HDR today: the run script's HDR fallback only drops a title default)
	return p;
}

} // namespace Picture::Control
