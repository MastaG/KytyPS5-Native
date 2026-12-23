#include "graphics/picture/run/workerHooks.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/dump.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/session.h"

namespace NativeUpscaler {

namespace {
// ---- The upscaler's frames ----------------------------------------------------------------------------------------
struct FrontFrame: Upscale::OwedFrame {
	std::shared_ptr<const Snapshot> captured;
};
} // namespace

const Snapshot& CapturedOf(const Upscale::OwedFrame& f) {
	return *static_cast<const FrontFrame&>(f).captured;
}
// The end of this frame's commands is to be waited for, and with a gate its picture. Caller holds g_mutex.
void OweFrame(const std::shared_ptr<Snapshot>& s) {
	auto f     = std::make_shared<FrontFrame>();
	f->id      = s->id;
	f->numbers = s->n;
	if (s->gated) { // (only then has the start ended, whose thread writes g_layout; and only then does anybody ask for these sizes)
		const auto& out   = g_layout.region[kOutput];
		f->numbers.render = {s->dims[kColor][0], s->dims[kColor][1]};
		f->numbers.output = {std::min(s->dims[kOutput][0], out.w), std::min(s->dims[kOutput][1], out.h)}; // (the output resolution setting)
	}
	f->gated        = s->gated;
	f->compute_ring = s->compute_ring;
	f->pipelining   = s->stage != kPssrStage;
	f->late_reader  = s->stage == kPssrStage;
	f->captured     = s;
	g_worker.Owe(std::move(f));
	StartWorker();
}

// The frame worker's hooks (picture/upscale/frameWorker.h).
void BetweenFrames() {
	g_session.StopWhenDrained([] {
		std::lock_guard lock(g_mutex); // (InsertFrame is under it from letting a frame in until OweFrame)
		return g_worker.ImagesUse();
	});
}
Upscale::Way WayOfFrame() {
	const Mode mode = GetMode();
	return mode == Mode::Hlx ? Upscale::Way::Upscale : mode == Mode::Roundtrip || mode == Mode::Passthrough ? Upscale::Way::Copy : Upscale::Way::None;
}
void CompleteNumbers(Upscale::FrameNumbers& n) {
	if (g_hlx_reset.exchange(false)) n.reset = 1u; // (it stays with the frame, should that be sent a second time)
	// The Sharpening row's for this game; -1 (Game): what the title passes its own upscaler (a TAA title passes none).
	if (const int sharp = g_choices.Now().sharpness; sharp >= 0) {
		n.sharpen   = sharp > 0 ? 1u : 0u;
		n.sharpness = static_cast<float>(sharp) / 10.0f;
	}
}

namespace {
// For tools/verify_contract.py --log: decoded from the descriptors the named jobs were verified with.
void LogResources(const Snapshot& s) {
	std::string list;
	for (unsigned i = 0; i < kResCount; i++) {
		const auto& r = s.res[i];
		char        buf[320];
		std::snprintf(buf, sizeof(buf),
		              "%s{\"name\":\"%s\",\"present\":%s,\"gpu_va\":\"0x%llx\",\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"dcc\":%d,"
		              "\"write_compress\":%d,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
		              i ? "," : "", kNames[i], r.present ? "true" : "false", static_cast<unsigned long long>(r.t.Base40()),
		              r.t.Width5() + 1u, r.t.Height5() + 1u, static_cast<unsigned>(r.t.Format()), static_cast<unsigned>(r.t.TileMode()),
		              r.t.MetaCompress() ? 1 : 0, r.t.WriteCompress() ? 1 : 0, r.t.fields[0], r.t.fields[1], r.t.fields[2],
		              r.t.fields[3], r.t.fields[4], r.t.fields[5], r.t.fields[6], r.t.fields[7]);
		list += buf;
	}
	LogJson("{\"event\":\"resources\",\"invocation\":%llu,\"resources\":[%s]}", static_cast<unsigned long long>(s.id), list.c_str());
}
// (Diagnostics::dump_count)
void DumpSome(const Snapshot& s) {
	const unsigned  count = g_switches.diagnostics.dump_count, every = g_switches.diagnostics.dump_every;
	static unsigned dumped = 0;
	if (dumped >= count || (s.id != 1 && s.id % every != 0)) return;
	dumped++;
	for (unsigned i = 0; i < kResCount; i++) {
		if (i != kExposure) Dump(s, i);
	}
}
void LogGuides(const Snapshot& s, bool reached) {
	LogJson("{\"event\":\"framegen_boundary\",\"invocation\":%llu,\"reached\":%d,\"set\":%d,\"render\":[%u,%u],"
	        "\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"frame_ms\":%.4g,\"mv_scale\":[%.6g,%.6g],\"jitter\":[%.4g,%.4g]}",
	        static_cast<unsigned long long>(s.id), reached ? 1 : 0, s.fg_set, s.dims[kDepth][0], s.dims[kDepth][1],
	        s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.frame_ms, s.n.motion_scale[0], s.n.motion_scale[1], s.n.jitter[0], s.n.jitter[1]);
}
void LogFrame(const Snapshot& s, uint8_t reset) {
	LogJson("{\"event\":\"camera\",\"invocation\":%llu,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"meters\":%.6g,\"sharpen\":%u,\"sharpness\":%.4g}",
	        static_cast<unsigned long long>(s.id), s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.metres_per_unit, s.n.sharpen, s.n.sharpness);
	LogJson("{\"event\":\"boundary\",\"invocation\":%llu,\"mode\":\"%s\",\"render\":[%u,%u],\"output\":[%u,%u],\"jitter\":[%.6g,%.6g],"
	        "\"mv_scale\":[%.6g,%.6g],\"pre_exposure\":%.6g,\"reset\":%d,\"frame_ms\":%.4g}",
	        static_cast<unsigned long long>(s.id), Control::Name(GetMode()), s.n.render.w, s.n.render.h, s.n.output.w, s.n.output.h, s.n.jitter[0], s.n.jitter[1],
	        s.n.motion_scale[0], s.n.motion_scale[1], s.n.pre_exposure, reset, s.n.frame_ms);
}
} // namespace

void FrameInputsDone(const Upscale::OwedFrame& f, bool reached) {
	const Snapshot& s     = CapturedOf(f);
	const bool      noted = s.id <= 4 || s.id % 600 == 0;
	if (s.fg_set >= 0) FgComplete(s.fg_set, reached);
	if (!s.gated) {
		if (noted) LogGuides(s, reached);
		return;
	}
	if (!reached) {
		if (s.stage == kPssrStage) g_hlx_reset.store(true); // (a PSSR frame the helper never saw: its history restarts)
		return;
	}
	if (s.id <= 2) LogResources(s);
	DumpSome(s);
	if (noted) LogFrame(s, f.numbers.reset);
}

namespace {
// KYTY_NATIVE_UPSCALER_STALL: from the GPU's two clock stamps, how long frames stood at their gates. The frame 8 back has long resumed.
void MeasureStall(uint64_t now, float upscaler_ms) {
	if (!g_switches.diagnostics.stall || now <= 8) return;
	static double   sum = 0, longest = 0;
	static unsigned stalls = 0;
	auto*           p      = reinterpret_cast<volatile uint64_t*>(g_control.Cpu() + kStamps + ((now - 8) % kSlots) * 16u);
	const uint64_t  from = p[0], to = p[1];
	p[0] = 0;
	p[1] = 0;
	if (from == 0 || to <= from || to - from >= 100000000ull) return;
	const double ms = static_cast<double>(to - from) * 1e3 / 100e6; // 100 MHz GPU clock (BC-250)
	sum += ms;
	longest = std::max(longest, ms);
	if (++stalls % 300 != 0) return;
	LogJson("{\"event\":\"hlx_stall\",\"invocation\":%llu,\"stall_ms_mean\":%.3f,\"stall_ms_max\":%.3f,\"hlx_gpu_ms_last\":%.3f}",
	        static_cast<unsigned long long>(now), sum / 300, longest, static_cast<double>(upscaler_ms));
	sum = longest = 0;
}
} // namespace

void FrameServed(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a) {
	const Snapshot& s = CapturedOf(f);
	if (a.end == Upscale::FrameEnd::Ok) {
		g_last_hlx_ms = a.gpu_ms;
		if (g_session.ServedInARow() >= 180 && s.stage != kPssrStage) g_pool.GiveSoon(); // FSR3's working memory has been idle for ~3 s
	} else if (s.stage == kPssrStage) {
		std::fprintf(stderr, "[native PSSR] helper failed for boundary %llu (packet %llu): spatial output\n", static_cast<unsigned long long>(s.id),
		             static_cast<unsigned long long>(s.source_id));
	}
	MeasureStall(s.id, a.gpu_ms);
}

} // namespace NativeUpscaler
