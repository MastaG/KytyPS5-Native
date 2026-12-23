#include "graphics/picture/run/taaRoute.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <tuple>
#include <utility>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/taa/diagnostics.h"
#include "graphics/picture/adapters/taa/keepTaa.h"
#include "graphics/picture/adapters/taa/run.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/codeCreated.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/pssrRoute.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/frame.h"

namespace NativeUpscaler {

namespace {
// ---- A game's own TAA (picture/adapters/taa) ---------------------------------------------------------------------
// The adapter finds the pass and reads it; what it found is handed on from here: to the boundary at that very dispatch, to the later pass
// that converts the TAA's result, or to the last pass of the frame. All under g_mutex.

// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1: the game's TAA always runs, and the upscaler takes its result at the last pass, with no jitter.
// KYTY_UPSCALER_KEEP_TAA_HASHES=1: only while a pass runs that the profile lists (keep_taa_shader_hashes). KYTY_UPSCALER_KEEP_TAA_LOG=1 logs
// the passes there are. All for a last pass that reads a table.
Taa::KeepTaa& KeepTaaHere() {
	static auto& keep = *[] {
		const bool table = Prof().LastPassHasTable();
		const auto pass  = Prof().last_pass.value_or(Picture::Facts::LastPass {});
		return new Taa::KeepTaa({.always     = table && g_switches.taa.keep_always,
		                         .by_pass    = table && g_switches.taa.keep_by_pass,
		                         .passes     = pass.keep_taa,
		                         .hdr_passes = pass.keep_taa_hdr,
		                         .log        = table && g_switches.diagnostics.log_keep_taa});
	}();
	return keep;
}
} // namespace

// Asked once a frame, at its TAA; what follows in the frame asks g_handover.
bool CompositeKeepsTaa() { return KeepTaaHere().NextFrame(); }
bool CompositeRouteWanted() {
	return StartupSized() && Prof().last_pass && g_choices.Now().level > 0 && GetMode() == Mode::Hlx && !PssrSession();
}
// What the title's TAA holds beside the four images (Facts::ExactInputs): the upscaler gets it, and takes only exact frames. Null: nothing is
// known, or the switch is off. From dmorazasanchez's fork (68c0ce0f5, a195117ee, db9e8a254).
const Picture::Facts::ExactInputs* ExactInputsHere() {
	const auto& taa = Prof().taa;
	return g_switches.taa.exact_inputs && taa && taa->exact && !PssrSession() ? &*taa->exact : nullptr;
}

bool TaaWanted() {
	return Prof().taa && !PssrSession(); // (KYTY_NATIVE_PSSR=hlx-hdr: the PSSR packets are the route; no TAA work is armed)
}
void ShaderCreated(uint64_t code) { Gpu::CodeCreated(code); }
void TaaNoteIndirect(uint64_t shader, bool compute_ring) {
	if (Prof().taa) TheTaa().Indirect(shader, compute_ring);
}
UpscaleCalls UpscaleCallsBy() {
	if (Prof().taa) return Prof().TaaIsDraw() || PssrSession() ? UpscaleCalls::None : UpscaleCalls::ByShader;
	return Enabled() ? UpscaleCalls::ByPacket : UpscaleCalls::None;
}
bool StartsUpscaleCall(uint64_t shader) { return UpscaleCallsBy() == UpscaleCalls::ByShader && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Taa; }
uint32_t UpscaleCallPackets(uint64_t* packets, uint32_t room) {
	std::lock_guard guard(g_mutex);
	uint32_t        n = 0;
	for (const auto& s: g_pending) {
		if (n < room && s->job_packets[0] != 0) packets[n++] = s->job_packets[0];
	}
	return n;
}

void NoteKeepTaaShader(uint64_t shader, bool dispatch) {
	auto& keep = KeepTaaHere();
	if (!keep.Watching()) return;
	keep.Saw(shader, dispatch, {.hdr = CompositeHdr(), .hdr_from_pass = g_composite_seen.load(std::memory_order_relaxed) >= 0, .taa_runs = TheTaa().Runs()});
}

namespace {
// ---- The TAA adapter's place in this file ----
Taa::Diagnostics::Options TaaDiagnosticsWanted() {
	const auto&               d = g_switches.diagnostics;
	Taa::Diagnostics::Options o {.log_images = d.log_shaders, .images_of = d.table_of, .find_image = d.find_image, .find_size = d.find_size,
	                             .log_render = d.log_render};
	if (d.find_size_in) std::tie(o.scan_from, o.scan_to) = *d.find_size_in;
	return o;
}
} // namespace

Taa::Adapter& TheTaa() {
	static auto& taa = *new Taa::Adapter(Prof(), {.jitter_measured_at = g_switches.taa.jitter_measured_at,
	                                              .log_shaders        = g_switches.diagnostics.log_shaders,
	                                              .diagnostics        = TaaDiagnosticsWanted(),
	                                              .began              = Picture::LedgerCallBegan},
	                                     TheCalibration());
	return taa;
}
bool OutputsDecided() { return TheTaa().OutputKnown(); }
void DepthDonorScan(uint64_t shader, const uint32_t* ud, uint32_t have) { TheTaa().Depth().Dispatched(shader, ud, have); }

namespace {
// Caller holds g_mutex.
void QueueForBoundary(std::shared_ptr<Snapshot> s) {
	if (g_pending.size() >= 32) g_pending.pop_front();
	g_pending.push_back(std::move(s));
}
// The TAA pass has been seen: this is the game its profile was made for.
void FirstTaaRun() {
	static std::once_flag once;
	std::call_once(once, [] {
		LogJson("{\"event\":\"fingerprint\",\"ok\":1,\"profile\":\"%s\",\"taa_shader\":\"0x%016llx\"}", Prof().title.c_str(),
		        static_cast<unsigned long long>(Prof().taa->shader));
		EnsureSettings();
		g_title_state = 1;
	});
}
Taa::Adapter::Route TaaRoute() {
	const auto* exact = ExactInputsHere();
	return {.exact          = GetMode() == Mode::Hlx && !Calibrating() ? exact : nullptr,
	        .creation_flags = g_layout_flags.load(std::memory_order_acquire)};
}
void HandOverTaa(const Taa::Run& run, Snapshot s) {
	std::lock_guard guard(g_mutex);
	// (with the upscaler only the frames it takes count: the shader can also run for another image)
	if (GetMode() != Mode::Hlx) g_last_output = (s.n.output.w << 16u) | (s.n.output.h & 0xffffu);
	// For the last pass a frame is counted there; its TAA run is no frame of its own to frame generation. While the TAA is measured it is one:
	// frame generation's guides and every gate go by the ids of one count, which must never fall back.
	s.for_last_pass = CompositeRouteWanted() && !Calibrating();
	s.id            = s.for_last_pass ? ++g_deferred_taa_sequence : ++g_sequence;
	if (Calibrating()) TheCalibration().AtDispatch(s.id, run.ud.registers.data(), run.ud.have, s.n.render); // (the id its guide set gets)
	NoteInvocation(s);
	TheTaa().Taken(run, s);
	auto frame = std::make_shared<Snapshot>(std::move(s));
	if (Prof().taa && Prof().taa->converter) {
		g_consumer_taa = std::move(frame);
		return;
	}
	QueueForBoundary(std::move(frame));
}
// The pass that converts the TAA's result writes `image`: when that is where the last run's result goes, the upscaler takes this pass's place.
void HandOverConverted(const Taa::Pass& pass, const Resource& image) {
	std::lock_guard lock(g_mutex);
	if (g_consumer_taa == nullptr || g_consumer_taa->res[kOutput].t.Base40() != image.t.Base40()) return;
	auto s    = std::exchange(g_consumer_taa, nullptr);
	s->packet = pass.packet;
	s->shader = pass.shader;
	QueueForBoundary(std::move(s));
}
// A run of the TAA, whatever becomes of it: only HandOver gives the last pass something new. A run whose size cannot be read counts as the
// scene's: at worst one frame shows the scene as the game has it, where another frame's motion would smear it.
void NoteTaaRun(Picture::Size render) {
	std::lock_guard lock(g_mutex);
	g_handover.NextRun(render == Picture::Size {} || render == Titles::LevelSize(g_choices.Now().level));
}
} // namespace

bool JitterRefused() { return TheTaa().JitterRefused(); }

bool DepthTargetWanted() {
	return Prof().taa && Prof().taa->images.depth_from_target;
}
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t zinfo) { TheTaa().Depth().Wrote(base, {w, h}, zinfo); }

bool TaaBoundaryBeforeDispatch() { return Prof().TaaIsDraw(); }
bool TaaRasterShaderMatch(uint64_t shader) { return Prof().TaaIsDraw() && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Taa; }
bool TaaRasterConsumerMatch(uint64_t shader) { return Prof().TaaIsDraw() && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Reader; }
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output) {
	if (output != 0 && TaaRasterShaderMatch(shader)) TheTaa().Raster().Drawn(ud, have, output);
}

void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring) {
	if (PssrSession()) return;
	const Taa::Pass pass {.packet = packet, .shader = shader, .ud = ud, .have = ud_have, .compute_ring = compute_ring};
	const auto      found = TheTaa().Recognise(pass);
	if (found.converted) HandOverConverted(pass, *found.converted);
	const auto& run = found.run;
	if (!run) return;
	FirstTaaRun();
	auto captured = TheTaa().Capture(*run, TaaRoute());
	NoteTaaRun(captured.render);
	if (!captured.refused.empty()) NoteFailure(false, std::move(captured.refused));
	if (captured.frame) HandOverTaa(*run, std::move(*captured.frame));
}

} // namespace NativeUpscaler
