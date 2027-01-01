#include "graphics/picture/adapters/motionInput.h"

#if defined(__linux__)
#include <atomic>
#include <bit>

namespace Picture::Adapters {
namespace {
using namespace Gpu;

static_assert(Get(SetId::Mv).stride == MotionReconstruct::kTableBytes && Get(SetId::EarlyMv).stride == MotionReconstruct::kTableBytes &&
              Get(ProgramId::MvUe4).vgprs == MotionReconstruct::kVgprs);

void EmitCopy(Words& out, const ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, TableRef table, bool compute_ring) {
	WriteImages(page.Table(table), {&frame.res[kMotion].t, &to.image});
	Dispatch(out, page, {.program = CopyFor(to.plane.format), .table_va = page.TableVa(table), .w = to.size.w, .h = to.size.h, .s4 = to.plane.pitch,
	                     .compute_ring = compute_ring});
}

void EmitAddingCopy(Words& out, const ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, TableRef table, bool compute_ring) {
	auto* const words = page.Table(table);
	WriteImages(words, {&frame.res[kMotion].t, &to.image});
	for (int i = 0; i < 2; i++) words[16 + i] = std::bit_cast<uint32_t>(frame.n.motion_bias[i]);
	Dispatch(out, page, {.program = ProgramId::Copy2Add, .table_va = page.TableVa(table), .w = to.size.w, .h = to.size.h, .compute_ring = compute_ring});
}

void LogOnce(const CapturedFrame& frame, const MotionTarget& to, const MotionReconstruct::Params& p) {
	static std::atomic<bool> logged {false};
	if (logged.exchange(true)) return;
	LogJson("{\"event\":\"motion_reconstruct\",\"kind\":\"ue4_velocity_depth_v1\",\"size\":[%u,%u],\"velocity_format\":%u,"
	        "\"depth_format\":%u,\"matrix_off\":%u,\"scale\":%.6f,\"bias\":%.6f}",
	        to.size.w, to.size.h, static_cast<unsigned>(frame.res[kMotion].t.Format()), static_cast<unsigned>(frame.res[kDepth].t.Format()), p.matrix_off,
	        static_cast<double>(p.velocity_scale), static_cast<double>(p.velocity_bias));
}
} // namespace

void EmitMotionInput(Words& out, const ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, TableRef copy, TableRef rebuilt,
                     const MotionReconstruct::Params* rebuild, bool compute_ring) {
	if (rebuild == nullptr && (frame.n.motion_bias[0] != 0 || frame.n.motion_bias[1] != 0)) {
		EmitAddingCopy(out, page, frame, to, rebuilt, compute_ring);
		return;
	}
	if (rebuild == nullptr) {
		EmitCopy(out, page, frame, to, copy, compute_ring);
		return;
	}
	LogOnce(frame, to, *rebuild);
	MotionReconstruct::WriteTable(page.Table(rebuilt), frame.res[kMotion].t.fields, to.image.fields, frame.res[kDepth].t.fields,
	                              frame.mv_view.data(), *rebuild);
	Dispatch(out, page, {.program = ProgramId::MvUe4, .table_va = page.TableVa(rebuilt), .w = to.size.w, .h = to.size.h, .s4 = to.plane.pitch,
	                     .compute_ring = compute_ring});
}

} // namespace Picture::Adapters
#endif
