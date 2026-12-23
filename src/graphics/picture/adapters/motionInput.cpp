#include "graphics/picture/adapters/motionInput.h"

#if defined(__linux__)
#include <atomic>

namespace Picture::Adapters {
namespace {
using namespace Gpu;

static_assert(Get(SetId::Mv).stride == MotionReconstruct::kTableBytes && Get(ProgramId::MvUe4).vgprs == MotionReconstruct::kVgprs);

void EmitCopy(Words& out, const ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, uint32_t table, bool compute_ring) {
	WriteImages(reinterpret_cast<volatile uint32_t*>(page.Cpu() + table), {&frame.res[kMotion].t, &to.image});
	Dispatch(out, page, {.program = CopyFor(to.plane.format), .table_va = page.Va() + table, .w = to.size.w, .h = to.size.h, .s4 = to.plane.pitch,
	                     .compute_ring = compute_ring});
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

void EmitMotionInput(Words& out, const ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, uint32_t copy_table, uint32_t slot,
                     const MotionReconstruct::Params* rebuild, bool compute_ring) {
	if (rebuild == nullptr) {
		EmitCopy(out, page, frame, to, copy_table, compute_ring);
		return;
	}
	LogOnce(frame, to, *rebuild);
	const uint32_t table = slot % kSlots;
	MotionReconstruct::WriteTable(page.Table(SetId::Mv, table), frame.res[kMotion].t.fields, to.image.fields, frame.res[kDepth].t.fields,
	                              frame.mv_view.data(), *rebuild);
	Dispatch(out, page, {.program = ProgramId::MvUe4, .table_va = page.TableVa(SetId::Mv, table), .w = to.size.w, .h = to.size.h, .s4 = to.plane.pitch,
	                     .compute_ring = compute_ring});
}

} // namespace Picture::Adapters
#endif
