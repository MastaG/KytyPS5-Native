#include "graphics/picture/run/status.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/imagePipeline.h"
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
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/pssrRoute.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/wire.h"
#include "graphics/presentation/postFx.h"
#include "loader/pssrUnlock.h"
#include "loader/renderDrsBounds.h"

namespace NativeUpscaler {

namespace {
// ---- What the menu is told (graphics/picture/control/upscalerStatus.h) ----
Control::UpscalerFacts UpscalerFactsNow() {
	const auto             up  = g_choices.Now().upscaler;
	const auto             run = g_session.Now();
	Control::UpscalerFacts f {.upscaler = up, .full_missing = g_full_missing.load()};
	f.not_built    = up == UpscalerKind::HlxDlss && !HlxDlssBuilt();
	f.frame_failed = run.failed == Upscale::FailedAt::Frame;
	f.start_failed = run.failed == Upscale::FailedAt::Start;
	f.no_memory    = run.no_room;
	f.gpu_stuck    = g_session.GpuStuckTwice();
	f.files_missing = f.start_failed && up != UpscalerKind::Fsr3 && !Upscale::HelperSetUp(HlxPaths());
	f.runs         = Upscale::IsUp(run);
	f.pssr         = PssrRoute();
	if (f.pssr) {
		const auto now         = g_pssr.Now();
		f.packets.upscaled     = PssrSession();
		f.packets.plain_reason = now.plain_reason;
		if (now.plain_since_ms != 0) f.packets.plain_seconds = std::max(0.0, MonoSec() - static_cast<double>(now.plain_since_ms) / 1e3);
		f.packets.unwritten_ms = now.unwritten_ms;
		f.packets.taken        = g_pssr.Upscaled().load();
		return f;
	}
	f.title_supported  = TitleSupported();
	f.own_lent         = g_pool.Away();
	f.own_waits        = g_pool.Short() && Upscale::GameUpscales(run, GetMode() == Mode::Hlx);
	f.packets_refused  = g_switches.pssr.mode == Pssr::Mode::HlxHdr && !PssrSession() && g_pssr.Now().unwritten_ms >= 0;
	f.old_profile      = Prof().outdated;
	f.input_proven     = g_check.Passed();
	f.input_unreadable = g_check.GaveUp();
	f.hdr_refused      = CompositeSdrOnly() && g_title_hdr.load() && GetMode() == Mode::Hlx;
	if (CompositeRouteWanted()) f.refused_size = g_render_size.RefusedSize();
	f.jitter_refused = JitterRefused();
	f.calibration_waits = g_fg_stage.MeasureWaits();
	f.images_refused = g_misfits.Lasting();
	f.calibrating    = Calibrating;
	return f;
}
} // namespace

void Report(const char* row, const std::optional<Control::Shortfall>& s) {
	if (s) {
		ImagePipeline::ReportFallback(row, s->asked, s->running, s->why, s->waits);
	} else {
		ImagePipeline::ClearFallback(row);
	}
}

namespace {
// HLX DLSS on Vulkan was asked for, and the helper says it serves on D3D12. A helper that does not say is not reported.
bool BackendFellBack() {
	return g_switches.helper.vulkan && g_choices.Now().upscaler == UpscalerKind::HlxDlss && Upscale::IsUp(g_session.Now()) &&
	       g_session.RunsOn().on == Wire::kRunsD3d12;
}
void LogBackend() {
	std::string why = g_session.RunsOn().why;
	if (why.empty()) why = "the helper did not take its Vulkan route";
	static std::string logged; // (GameMenuTick: one thread at a time)
	if (why == std::exchange(logged, why)) return;
	LogJson("{\"event\":\"hlx_backend\",\"asked\":\"vulkan\",\"runs\":\"d3d12\",\"why\":%s}",
	        nlohmann::json(why).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
}
// With the title's own upscaler in place of Kyty's, CAS takes the Sharpening row's step; back on Kyty's, its own sharpening.
void SharpenWith(bool title_stands_in) {
	static bool before = false;
	if (title_stands_in) Libs::Graphics::PostFx::SetSharpenStep(Libs::Graphics::PostFx::SharpenStep(), false); // (each time: the row may have changed)
	if (title_stands_in == std::exchange(before, title_stands_in)) return;
	if (!title_stands_in) ApplySharpen();
	LogJson("{\"event\":\"sharpen\",\"follows\":\"%s\"}", title_stands_in ? "the title's own upscaler (CAS)" : "Kyty's upscaler");
}
// Why Kyty has no way into this title. Null: it has one, or the title's own FSR 3 has yet to run and show whether the profile is its.
const char* NoProfile() {
	if (!Prof().usable) return Prof().path.empty() ? Control::kNoProfile : Control::kProfileUnusable;
	return g_title_state.load(std::memory_order_acquire) < 0 ? Control::kProfileOfOther : nullptr;
}
Control::WayIn WayInto() {
	const bool deciding = Loader::PssrUnlock::Deciding();
	const auto pssr     = PssrRoute() ? Control::PssrWay::Open : deciding ? Control::PssrWay::NotKnownYet : Control::PssrWay::None;
	return Control::WayInto(TitleSupported(), pssr);
}
} // namespace

bool PssrRoute() { return Loader::PssrUnlock::Enabled() || PssrSession(); }
bool OutputUnused() {
	const auto now = g_choices.Now();
	// (each packet of PSSR brings its render size; an engine that takes the output itself writes at it: loader/renderDrsBounds.h)
	return now.output_h != 0 && now.level < 0 && !PssrSession() && !Loader::RenderDrsBounds::State().target;
}
std::string Status() {
	if (const auto way = WayInto(); way != Control::WayIn::There) {
		const char* why = way == Control::WayIn::None ? NoProfile() : nullptr;
		return why != nullptr ? Control::WithoutProfile(g_switches.start, FrameGen(), why).status : "";
	}
	const auto now  = g_choices.Now();
	const auto out  = LastOutput();
	const bool ours = now.upscaler != UpscalerKind::Game, runs = ours && Control::UpscalerState(UpscalerFactsNow()).AsAsked();
	return Control::StatusText({.as_asked       = runs,
	                            .upscaler_ms    = static_cast<double>(g_last_hlx_ms.load()),
	                            .output_unused  = ours && OutputUnused(),
	                            .sized_in_play  = Prof().render_sizes.has_value(),
	                            .size_no_effect = Prof().render_sizes && now.level >= 0 && out != Picture::Size {} && out != Titles::kFullOutput,
	                            .slower_shaders = runs && now.upscaler == UpscalerKind::Hlx && !HlxTierNote().empty(),
	                            .old_profile    = Prof().outdated});
}

// The rows that do not run as asked, into ImagePipeline's store: the only place that reports or clears them. From the menu's tick (presents and
// direct flips), every half second at most.
void FallbackTick() {
	static double last = -1;
	const double  time = MonoSec();
	const bool    pssr = PssrRoute(); // (a title with the route and no upscaler profile: its notice only)
	if (last >= 0 && time - last < 0.5) return;
	last = time;
	if (const auto way = WayInto(); way != Control::WayIn::There) {
		const char* why = way == Control::WayIn::None ? NoProfile() : nullptr;
		if (why == nullptr) return;
		const auto missing = Control::WithoutProfile(g_switches.start, FrameGen(), why);
		if (missing.upscaler) Report("upscaler", missing.upscaler);
		if (missing.framegen) Report("framegen", missing.framegen);
		return;
	}
	if (pssr) EnsureSettings(); // (the upscaler the settings choose, before the first packet)
	const auto up = g_choices.Now().upscaler;
	// The engine's own TAA upsampling follows the upscaler asked for: on with Kyty's, so it writes at the output size.
	if (Prof().taa && !Prof().taa->upscaling_shaders.empty()) Loader::RenderDrsBounds::WantUpsampling(up != UpscalerKind::Game);
	if (up == UpscalerKind::Hlx) (void)HlxTierNote(); // (its log line comes also when no menu is opened)
	// Without a grant the stage says why (FgFacts). With one: a frame refused for its jitter has no guides either, whichever upscaler runs.
	const bool        takes = FgWanted() && FgReadsGuides(FgChoice()) && !Calibrating();
	const std::string shown = Control::WhyNoGuides(Picture::LedgerMissing(takes)), why = takes && JitterRefused() ? Control::kUnusable : shown;
	Report("framegen_inputs", !why.empty() ? std::optional<Control::Shortfall>({FrameGenName(FrameGen()), "paused", why, true}) : std::nullopt);
	Report("framegen_hud", Control::HudWithTheScene(HudCopyRefused()));
	const bool d3d12 = BackendFellBack();
	if (d3d12) LogBackend();
	Report("hlx_backend", d3d12 ? std::optional<Control::Shortfall>({"Vulkan", "D3D12", "it did not start on this PC"}) : std::nullopt);
	// (a helper that ended is being cleared away, 5 s at most: how it ended, the reason to give, is known after that)
	if (const auto run = g_session.Now(); run.failed == Upscale::FailedAt::Frame && Upscale::StopAhead(run)) return;
	const auto facts = UpscalerFactsNow();
	const auto state = Control::UpscalerState(facts);
	Report("upscaler", Control::UpscalerRow(state, g_refusal.Get(), facts));
	SharpenWith(state.running == UpscalerName(UpscalerKind::Game) && !state.starting);
}

bool Enabled() { return TitleSupported(); }

} // namespace NativeUpscaler
