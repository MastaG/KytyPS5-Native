#include "graphics/picture/run/upscaler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

#include "graphics/native_gpu/imagePipeline.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/order.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/wire.h"
#include "loader/pssrUnlock.h"

namespace NativeUpscaler {

namespace {
using Gpu::Plain2D;
using Gpu::Plain2DShape;
} // namespace

// ---- The running upscaler (graphics/picture/upscale) --------------------------------------------------------------
const Upscale::HelperPaths& HlxPaths() {
	return g_switches.helper.paths;
}
// Which shader set FSR 4 took, for the menu's status line. (Never freed, as HlxPaths.)
Upscale::TierNote& HlxTier() {
	static auto& tier = *new Upscale::TierNote(HlxPaths());
	return tier;
}
std::string HlxTierNote() { // from Status() and FallbackTick(), never per frame
	return HlxTier().Note(MonoSec());
}

void StartWorker() {
	g_worker.Start();
}
// The running upscaler goes once no frame of it is owed, and with it its memory.
void RequestHlxStop() {
	g_session.AskStop();
}

// A frame the layout is too small for: `w`x`h` is what the region would need (`output`: the output region).
void FitMisfit(bool output, uint32_t w, uint32_t h, uint32_t have_w, uint32_t have_h) {
	if (Upscale::StopAhead(g_session.Now())) return;
	if (g_fit.Missed(output, {w, h}, {have_w, have_h})) RequestHlxStop(); // (between frames; the next invocation sets it up with the new needs)
}

// Checked once a run (the run script unpacks before the game).
bool HlxFullMissing() {
	static const bool missing = Upscale::NetworkMissing(HlxPaths(), Upscale::Network::Fsr4Full);
	return missing;
}

namespace {
Upscale::Network NetworkOf(UpscalerKind up) {
	switch (up) {
		case UpscalerKind::Hlx: return Upscale::Network::Fsr4;
		case UpscalerKind::HlxFull: return Upscale::Network::Fsr4Full;
		case UpscalerKind::HlxDlss: return Upscale::Network::Dlss;
		case UpscalerKind::Fsr3: return Upscale::Network::Fsr31;
		default: return Upscale::Network::None;
	}
}
} // namespace

// The network the present choice starts. None: the game's own upscaler, or a diagnostic mode.
Upscale::Network ChosenNetwork() {
	return GetMode() == Mode::Hlx ? NetworkOf(g_choices.Now().upscaler) : Upscale::Network::None;
}

namespace {
// What the network is told of the frames it will get. `pssr_flags`: a PSSR packet's own conventions (Pssr::UpscalerFlags); 0 on the other routes.
uint32_t CreateFlags(uint32_t pssr_flags) {
	// HDR, depth inverted, infinite far, dynamic resolution. No auto exposure: the title's FSR3 reads its default exposure
	// (FidelityFX's 1x1 R32G32 "DefaultExposure", 0 = exposure 1) with the title's own pre-exposure.
	// (HDR, inverted and infinite depth are not verified from the title's context flags.)
	uint32_t flags = 0x1u | 0x8u | 0x10u | 0x40u;
	if (Prof().taa && Prof().taa->creation_flags != 0) flags = Prof().taa->creation_flags; // (the TAA title's depth / HDR conventions)
	CalibratedHlxFlags(&flags); // (a calibrated static TAA: its measured depth convention)
	g_layout_hdr.store(CompositeHdr() ? 1 : 0);
	if (ExactInputsHere() != nullptr && LastPassScene().display_colours && CompositeRouteWanted()) {
		// The display-referred scene is gamma-encoded; FidelityFX's LDR default is linear. FSR 4 (HLX FSR 4
		// and Full) gets the perceptual-colour flag: PPSA38500's calibrated 0x79 becomes 0x158. DLSS (its LDR mode expects
		// encoded colour already) and FSR 3.1.4 (Kyty) get 0x58, as without the switch. (David's 68c0ce0f5.)
		const auto network = g_session.Now().network;
		flags              = Upscale::DisplayFlags(flags, network == Upscale::Network::Fsr4 || network == Upscale::Network::Fsr4Full);
	} else if (LastPassScene().display_colours && CompositeRouteWanted()) {
		flags &= ~(0x1u | 0x20u); // (display-referred scene: no HDR, no auto exposure)
	}
	if (const auto& wanted = g_switches.helper.flags) flags = *wanted;
	if (pssr_flags != 0) flags = pssr_flags;
	g_layout_flags.store(flags, std::memory_order_release);
	return flags;
}
} // namespace

// The control buffer (shader code, descriptor tables, flags): once, for the upscaler and frame generation.
bool EnsureControl() {
	return g_control.Ready() || g_control.Open({.transparent_ui_alpha_one = Hud::WaysFor(Prof(), {}).replay});
}

namespace {
// A PSSR packet's render-size regions: the packet's size; on a base-console entry whose title sets its own render size
// frame by frame (loader/pssrUnlock.h DynamicInputs, PPSA07631), at least the largest size its dynamic resolution allows
// now, so the size can change without a new layout (as the TAA route lays out for dynamic resolution).
void PssrRegionSize(const Snapshot& s, uint32_t* w, uint32_t* h) {
	*w = s.n.render.w;
	*h = s.n.render.h;
	if (Loader::PssrUnlock::DynamicInputs()) {
		uint32_t mw = 0, mh = 0;
		Loader::PssrUnlock::MaxRender(&mw, &mh);
		*w = std::max(*w, mw);
		*h = std::max(*h, mh);
	}
}

Picture::Upscale::Role RoleOf(unsigned res) { // (kExposure has none: no image of it is made)
	return static_cast<Picture::Upscale::Role>(res < kExposure ? res : res - 1u);
}
static_assert(kDepth == 1 && kMotion == 2 && kExposure == 3 && kReactive == 4 && kOutput == 6 && kDilatedDepth == 8);

// What the layout of the shared images depends on, for the invocation that starts the upscaler.
Picture::Upscale::LayoutFacts LayoutFactsOf(const Snapshot& s) {
	Picture::Upscale::LayoutFacts f;
	for (unsigned i = 0; i < kResCount; i++) {
		if (i == kExposure) continue;
		const auto& r  = s.res[i];
		auto&       to = f.source[static_cast<size_t>(RoleOf(i))];
		to.extent      = Gpu::SizeOf(r.t);
		to.format      = static_cast<uint32_t>(r.t.Format());
		to.present     = r.present;
		// (a velocity that mv_ue4.s converts is read through its own T#: its format was checked at the capture)
		to.usable      = r.present && (Prof().RebuildsMotion() && i == kMotion ? Plain2DShape(r.t) : Plain2D(r.t));
	}
	f.output       = {s.n.output.w, s.n.output.h};
	f.upscales     = GetMode() == Mode::Hlx;
	f.output_lines = static_cast<uint32_t>(Control::TargetLines(g_choices.Now()));
	if (const auto level = Titles::LevelSize(g_choices.Now().level); level.w != 0 && (f.output == Titles::kFullOutput || StartupSized())) {
		f.fixed_render = level;
	}
	const auto target = TargetSize();
	f.target          = {target.first, target.second};
	f.packet          = s.stage == kPssrStage;
	if (f.packet) {
		PssrRegionSize(s, &f.packet_render.w, &f.packet_render.h);
		f.packet_keeps_output = g_switches.pssr.tonemap;
	}
	f.taa              = Prof().taa.has_value();
	f.own_reactive     = ExactInputsHere() != nullptr;
	f.motion_two       = Prof().TaaIsDraw();
	f.motion_rebuilt   = Prof().RebuildsMotion();
	f.before_last_pass = CompositeRouteWanted();
	return f;
}
void LogLayout(const Picture::Upscale::LayoutFacts& facts, const Picture::Upscale::Fit& fit, const Picture::Upscale::ImageLayout& layout) {
	using Note         = Picture::Upscale::OutputNote;
	const auto &colour = g_layout.region[kColor], &output = g_layout.region[kOutput];
	if (facts.packet && layout.note == Note::Scaled) {
		LogJson("{\"event\":\"pssr_upscale_to\",\"size\":[%u,%u],\"render_max\":[%u,%u]}", output.w, output.h, colour.w, colour.h);
	} else if (facts.packet && layout.note != Note::None) {
		LogJson("{\"event\":\"hlx_output_kept\",\"route\":\"pssr\",\"why\":\"%s\",\"render_max_h\":%u,\"output_h\":%u}",
		        layout.note == Note::KeptForBridge ? "tonemap bridge" : "render above output", colour.h, facts.output_lines);
	} else if (layout.note == Note::KeptForRender && !g_output_kept_told.exchange(true)) {
		LogJson("{\"event\":\"hlx_output_kept\",\"why\":\"render above output\",\"render\":[%u,%u],\"output_h\":%u}", facts.fixed_render.w,
		        facts.fixed_render.h, facts.output_lines);
	}
	if (fit.on) {
		LogJson("{\"event\":\"upscaler_fit\",\"bytes\":%llu,\"bytes_without\":%llu,\"saved_mib\":%.1f,\"color\":[%u,%u],\"output\":[%u,%u],"
		        "\"output_from_extent\":%d,\"grows\":%d}",
		        static_cast<unsigned long long>(layout.bytes), static_cast<unsigned long long>(layout.bytes_unfitted),
		        (static_cast<double>(layout.bytes_unfitted) - static_cast<double>(layout.bytes)) / 1048576.0, colour.w, colour.h, output.w, output.h,
		        layout.output_as_target ? 1 : 0, g_fit.Grows());
	}
}
} // namespace

// On the start's own thread, once there is room: the shared images laid out for this frame's kind, and the server that makes them.
bool InitDevice(const Snapshot& s) {
	if (!EnsureControl()) {
		return false;
	}
	const auto facts  = LayoutFactsOf(s);
	const auto fit    = GetMode() == Mode::Hlx ? g_fit.Need() : Picture::Upscale::Fit {};
	const auto layout = Picture::Upscale::Plan(facts, fit);
	for (unsigned i = 0; i < kResCount; i++) g_layout.region[i] = i == kExposure ? Region {} : layout.At(RoleOf(i));
	g_fit_out_extent.store(layout.output_as_target);
	if (facts.packet) {
		g_pssr_layout_out_w.store(facts.output.w);
		g_pssr_layout_out_h.store(facts.output.h);
	}
	LogLayout(facts, fit, layout);
	uint64_t at = layout.bytes;
	if (GetMode() == Mode::Off) {
		at = 0; // (the choice went back to the title's own upscaler during the start: a stop follows)
	} else if (GetMode() == Mode::Hlx) {
		const auto images = at == 0 ? std::nullopt
		                            : g_session.Connect({.layout       = layout,
		                                                 .create_flags = [flags = facts.packet ? s.pssr_flags : 0u] { return CreateFlags(flags); },
		                                                 .pipelining   = !facts.packet});
		if (!images) {
			LogJson("{\"event\":\"error\",\"what\":\"hlx server\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
			return false;
		}
		for (unsigned k = 0; k < Wire::kRegions; k++) g_layout.hlx[kHlxOrder[k]] = (*images)[k];
	} else if (at == 0 || !g_staging.Create(at, false)) {
		LogJson("{\"event\":\"error\",\"what\":\"staging buffer\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
		return false;
	} else if (g_switches.diagnostics.fill_staging) {
		// (diagnostic) a recognisable pattern: a dump still showing it means no pack dispatch wrote there
		g_staging.Sync(true, false);
		std::memset(g_staging.cpu, 0xAB, at);
		g_staging.Sync(false, false);
	}
	g_layout.bytes = at;
	LogJson("{\"event\":\"device\",\"mode\":\"%s\",\"control_va\":\"0x%llx\",\"staging_va\":\"0x%llx\",\"staging_bytes\":%llu}",
	        Control::Name(GetMode()), static_cast<unsigned long long>(g_control.Va()), static_cast<unsigned long long>(g_staging.va),
	        static_cast<unsigned long long>(at));
	return true;
}
void ImagesGone() {
	g_layout.hlx = {};
	g_fit_out_extent.store(false);
}

// FSR3's memory comes back, unless a Kyty upscaler was chosen again meanwhile: it would come back beside the helper that starts now. (Decide
// asks again should that start fail.)
void PoolTakeSoon() {
	g_pool.TakeSoon([] {
		// A helper being stopped goes first (5 s at most): its ~0.5 GB is free before FSR3's memory comes back.
		for (int i = 0; i < 100 && Upscale::StopAhead(g_session.Now()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (!Upscale::GameUpscales(g_session.Now(), GetMode() == Mode::Hlx)) return true;
		g_session.ForgetServed();
		return false;
	});
}

// What an upscaler takes at these heights (image-options.json, "memory"). -1: not known.
long NeedMiB(UpscalerKind up, int render_h, int output_h) {
	return ImagePipeline::UpscalerNeedMiB(up, render_h, output_h, g_fit.On());
}
// Whether `up` fits beside the title. `given_back`: what goes back before it starts.
Memory::Room RoomFor(UpscalerKind up, int render_h, int output_h, long given_back, const char* where) {
	const auto ms   = Memory::ReadSystemMemory(true);
	const long need = NeedMiB(up, render_h, output_h);
	const auto room = g_switches.helper.room_guard ? Memory::Judge(ms, need, given_back) : Memory::Room::Fits;
	LogJson("{\"event\":\"upscaler_room\",\"where\":\"%s\",\"upscaler\":\"%s\",\"render_h\":%d,\"output_h\":%d,\"answer\":\"%s\",\"need_mib\":%ld,"
	        "\"given_back_mib\":%ld,\"available_mib\":%ld,\"swappable_mib\":%ld,\"gpu_mib\":%ld,\"gpu_limit_mib\":%ld}",
	        where, UpscalerName(up), render_h, output_h, Memory::Name(room), need, given_back, ms.available, ms.swappable, ms.gpu, ms.gpu_limit);
	return room;
}
// On the start's own thread, before anything is allocated: the title's own FSR3 gives its memory back first, and a start that would not fit
// even then does not happen (the title's own upscaler goes on, untouched).
bool MakeRoom(const Snapshot& s) {
	if (GetMode() != Mode::Hlx) return true;
	const auto up       = g_choices.Now().upscaler;
	const bool own_fsr3 = !Prof().taa && s.stage != kPssrStage;
	if (own_fsr3 && g_switches.game_fsr3.lend_memory) { // (its images are located some 60 frames after the check that lets a start happen)
		const double until = MonoSec() + 5.0;
		while (!g_pool.Located() && MonoSec() < until) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	// Frame generation gives way (memory/order.h). It takes the presenter's next flip and those until the GPU is done with the guides; a game that
	// does not flip meanwhile is not waited for longer than that.
	for (int i = 0; i < 150 && !Memory::MayTake(Memory::Stage::Upscaler, {.framegen_holds = g_fg_stage.Holds()}); i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	const auto level    = Titles::LevelSize(g_choices.Now().level);
	const bool sized    = level.h != 0;
	const int  render_h = s.stage == kPssrStage || !sized ? static_cast<int>(s.res[kColor].t.Height5() + 1u) : static_cast<int>(level.h);
	const int  output_h = s.stage == kPssrStage || sized ? Control::TargetLines(g_choices.Now()) : Titles::kFullLines;
	if (RoomFor(up, render_h, output_h, g_pool.MiB(), "start") != Memory::Room::Fits) {
		g_session.RefuseForMemory();
		return false;
	}
	g_pool.Give();
	return true;
}

} // namespace NativeUpscaler
