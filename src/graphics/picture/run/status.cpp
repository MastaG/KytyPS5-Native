// What the player is told: the menu's line, and the rows that do not run as asked.
#include <algorithm>
#include <atomic>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/report.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/wire.h"

namespace NativeUpscaler {

namespace {
// ---- What the menu is told (graphics/picture/control/upscalerStatus.h) ----
Control::UpscalerFacts UpscalerFactsNow() {
	const auto             up  = g_choices.Now().upscaler;
	const auto             run = g_upscaler.Session().Now();
	Control::UpscalerFacts f {.upscaler = up, .full_missing = g_choices.FullMissing()};
	f.not_built    = up == UpscalerKind::HlxDlss && !HlxDlssBuilt();
	f.frame_failed = run.failed == Upscale::FailedAt::Frame;
	f.start_failed = run.failed == Upscale::FailedAt::Start;
	f.no_memory    = run.no_room;
	f.gpu_stuck    = g_upscaler.Session().GpuStuckTwice();
	f.files_missing = f.start_failed && up != UpscalerKind::Fsr3 && !Upscale::HelperSetUp(g_switches.helper.paths);
	f.runs         = Upscale::IsUp(run);
	f.pssr         = g_title.PssrRoute();
	if (f.pssr) {
		const auto now         = g_pssr.Now();
		f.packets.upscaled     = g_title.PssrSession();
		f.packets.plain_reason = now.plain_reason;
		if (now.plain_since_ms != 0) f.packets.plain_seconds = std::max(0.0, MonoSec() - static_cast<double>(now.plain_since_ms) / 1e3);
		f.packets.unwritten_ms = now.unwritten_ms;
		f.packets.taken        = g_pssr.Upscaled().load();
		return f;
	}
	f.title_supported  = g_choices.Offered();
	f.own_lent         = g_upscaler.GameMemory().Away();
	f.own_waits        = g_upscaler.GameMemory().Short() && Upscale::GameUpscales(run, g_choices.Upscales());
	f.packets_refused  = g_switches.pssr.mode == Pssr::Mode::HlxHdr && !g_title.PssrSession() && g_pssr.Now().unwritten_ms >= 0;
	f.old_profile      = g_title.Profile().outdated;
	f.input_proven     = g_title.Verified();
	f.input_unreadable = g_title.Check().GaveUp();
	f.hdr_refused      = g_title.OnlySdrIsKnown() && g_title.WasToldHdr() && g_choices.Upscales();
	if (g_choices.UpscalesAtLastPass()) f.refused_size = g_render_size.RefusedSize();
	f.jitter_refused = JitterRefused();
	f.calibration_waits = g_guides.Stage().MeasureWaits();
	f.images_refused = g_misfits.Lasting();
	f.calibrating    = [] { return g_title.Calibrating(); };
	return f;
}

// HLX DLSS on Vulkan was asked for, and the helper says it serves on D3D12. A helper that does not say is not reported.
bool BackendFellBack() {
	return g_switches.helper.vulkan && g_choices.Now().upscaler == UpscalerKind::HlxDlss && Upscale::IsUp(g_upscaler.Session().Now()) &&
	       g_upscaler.Session().RunsOn().on == Wire::kRunsD3d12;
}
void LogBackend() {
	std::string why = g_upscaler.Session().RunsOn().why;
	if (why.empty()) why = "the helper did not take its Vulkan route";
	static std::string logged; // (GameMenuTick: one thread at a time)
	if (why == std::exchange(logged, why)) return;
	LogJson("{\"event\":\"hlx_backend\",\"asked\":\"vulkan\",\"runs\":\"d3d12\",\"why\":%s}",
	        nlohmann::json(why).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
}
// With the title's own upscaler in place of Kyty's, CAS takes the Sharpening row's step; back on Kyty's, its own sharpening.
void SharpenWith(bool title_stands_in) {
	static bool before = false;
	if (title_stands_in) kEmulator.set_sharpen_step(kEmulator.sharpen_step(), false); // (each time: the row may have changed)
	if (title_stands_in == std::exchange(before, title_stands_in)) return;
	if (!title_stands_in) g_choices.PassSharpenOn();
	LogJson("{\"event\":\"sharpen\",\"follows\":\"%s\"}", title_stands_in ? "the title's own upscaler (CAS)" : "Kyty's upscaler");
}
// Why Kyty has no way into this title. Null: it has one, or the title's own FSR 3 has yet to run and show whether the profile is its.
const char* NoProfile() {
	if (!g_title.Profile().usable) return g_title.Profile().path.empty() ? Control::kNoProfile : Control::kProfileUnusable;
	return g_title.Running() == Picture::Run::Title::Code::Other ? Control::kProfileOfOther : nullptr;
}
Control::WayIn WayInto() {
	const bool deciding = kEmulator.pssr_undecided();
	const auto pssr     = g_title.PssrRoute() ? Control::PssrWay::Open : deciding ? Control::PssrWay::NotKnownYet : Control::PssrWay::None;
	return Control::WayInto(g_choices.Offered(), pssr);
}
} // namespace

std::string Status() {
	if (const auto way = WayInto(); way != Control::WayIn::There) {
		const char* why = way == Control::WayIn::None ? NoProfile() : nullptr;
		return why != nullptr ? Control::WithoutProfile(g_switches.start, g_choices.Now().framegen, why).status : "";
	}
	const auto now  = g_choices.Now();
	const auto out  = g_choices.LastOutput();
	const bool ours = now.upscaler != UpscalerKind::Game, runs = ours && Control::UpscalerState(UpscalerFactsNow()).AsAsked();
	return Control::StatusText({.as_asked       = runs,
	                            .upscaler_ms    = static_cast<double>(g_upscaler.LastMs()),
	                            .output_unused  = ours && g_choices.OutputUnused(),
	                            .sized_in_play  = g_title.Profile().render_sizes.has_value(),
	                            .size_no_effect = g_title.Profile().render_sizes && now.level >= 0 && out != Picture::Size {} && out != Titles::kFullOutput,
	                            .slower_shaders = runs && now.upscaler == UpscalerKind::Hlx && !g_upscaler.TierNote().empty(),
	                            .old_profile    = g_title.Profile().outdated});
}

// The rows that do not run as asked, into Control's store: the only place that reports or clears them. From the menu's tick (presents and
// direct flips), every half second at most.
void FallbackTick() {
	static double last = -1;
	const double  time = MonoSec();
	const bool    pssr = g_title.PssrRoute(); // (a title with the route and no upscaler profile: its notice only)
	if (last >= 0 && time - last < 0.5) return;
	last = time;
	if (const auto way = WayInto(); way != Control::WayIn::There) {
		const char* why = way == Control::WayIn::None ? NoProfile() : nullptr;
		if (why == nullptr) return;
		const auto missing = Control::WithoutProfile(g_switches.start, g_choices.Now().framegen, why);
		if (missing.upscaler) Picture::Run::Report("upscaler", missing.upscaler);
		if (missing.framegen) Picture::Run::Report("framegen", missing.framegen);
		return;
	}
	if (pssr) g_choices.Load(); // (the upscaler the settings choose, before the first packet)
	const auto up = g_choices.Now().upscaler;
	// The engine's own TAA upsampling follows the upscaler asked for: on with Kyty's, so it writes at the output size.
	if (g_title.Profile().taa && !g_title.Profile().taa->upscaling_shaders.empty()) kEmulator.want_upsampling(up != UpscalerKind::Game);
	if (up == UpscalerKind::Hlx) (void)g_upscaler.TierNote(); // (its log line comes also when no menu is opened)
	// Without a grant the stage says why (FgFacts). With one: a frame refused for its jitter has no guides either, whichever upscaler runs.
	const bool        takes = g_guides.Stage().Runs() && g_guides.ReadsGuides(g_guides.Chosen()) && !g_title.Calibrating();
	const std::string shown = Control::WhyNoGuides(kEmulator.guides_missing(takes)), why = takes && JitterRefused() ? Control::kUnusable : shown;
	Picture::Run::Report("framegen_inputs", !why.empty() ? std::optional<Control::Shortfall>({FrameGenName(g_choices.Now().framegen), "paused", why, true}) : std::nullopt);
	Picture::Run::Report("framegen_hud", Control::HudWithTheScene(g_hud.CopyRefused()));
	const bool d3d12 = BackendFellBack();
	if (d3d12) LogBackend();
	Picture::Run::Report("hlx_backend", d3d12 ? std::optional<Control::Shortfall>({"Vulkan", "D3D12", "it did not start on this PC"}) : std::nullopt);
	// (a helper that ended is being cleared away, 5 s at most: how it ended, the reason to give, is known after that)
	if (const auto run = g_upscaler.Session().Now(); run.failed == Upscale::FailedAt::Frame && Upscale::StopAhead(run)) return;
	const auto facts = UpscalerFactsNow();
	const auto state = Control::UpscalerState(facts);
	Picture::Run::Report("upscaler", Control::UpscalerRow(state, g_refusal.Get(), facts));
	SharpenWith(state.running == UpscalerName(UpscalerKind::Game) && !state.starting);
}

} // namespace NativeUpscaler
