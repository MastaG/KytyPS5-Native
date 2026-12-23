#include "graphics/picture/adapters/testCopies.h"

#if defined(__linux__)
#include <algorithm>

namespace Picture::Adapters {
namespace {
bool CopiedOut(unsigned role, TestMode mode) {
	if (role == kExposure) return false;
	if (role == kOutput) return mode != TestMode::Passthrough;
	return role < kDilatedMotion || mode == TestMode::Probe;
}
Gpu::ProgramId PackFor(const Gpu::LinearPlane& plane) {
	return plane.format == Gpu::kRg16f ? Gpu::ProgramId::PackRg16f : Gpu::ProgramId::Pack;
}
} // namespace

uint32_t EmitTestCopies(Gpu::Words& before, Gpu::Words& after, FrameTables& at, const CapturedFrame& s, const Planes& planes, const FitRules& rules,
                        uint64_t buffer_va, TestMode mode) {
	const auto copy = [&](Gpu::Words& out, Gpu::ProgramId program, unsigned image, unsigned plane) {
		const auto& p     = planes[plane];
		const auto  table = at.Take();
		Gpu::WriteImageAndPlane(at.page.Table(table), s.res[image].t, p, buffer_va + p.offset);
		Gpu::Dispatch(out, at.page, {.program = program, .table_va = at.page.TableVa(table), .w = s.dims[image][0], .h = s.dims[image][1], .s4 = p.pitch,
		                             .compute_ring = at.compute_ring});
	};
	uint32_t left_out = 0;
	for (unsigned i = 0; i < kResCount; i++) {
		if (!CopiedOut(i, mode)) continue;
		if (Fits(s, i, planes, rules)) {
			copy(before, PackFor(planes[i]), i, i);
		} else {
			left_out |= 1u << i;
		}
	}
	if (mode == TestMode::Probe) return left_out;
	const unsigned from = mode == TestMode::Roundtrip ? kOutput : kColor;
	if (!Fits(s, kOutput, planes, rules) || !Fits(s, from, planes, rules) || s.dims[from] != s.dims[kOutput] ||
	    planes[from].format != planes[kOutput].format) {
		return left_out;
	}
	Gpu::Words work;
	copy(work, Gpu::ProgramId::Unpack, kOutput, from);
	const Gpu::TableRef flag = at.Own(Gpu::SetId::Flags);
	*at.page.Table(flag)     = 0u;
	Gpu::RunIf(after, at.page.TableVa(flag), work, at.compute_ring);
	return left_out;
}

void EmitDumpCopies(Gpu::Words& out, const Gpu::ControlPage& page, bool compute_ring, const CapturedFrame& s, const UpscalerImages& of, uint64_t buffer_va, unsigned dump) {
	uint32_t entry = 0;
	for (const unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}) {
		const Gpu::TableRef table {Gpu::SetId::Dump, dump, entry++ * 64u};
		const auto&         p = of.plane[i];
		if (!s.res[i].present || p.bytes == 0) continue;
		Gpu::WriteImageAndPlane(page.Table(table), i == kOutput ? of.image[i] : s.res[i].t, p, buffer_va + p.offset);
		Gpu::Dispatch(out, page, {.program = PackFor(p), .table_va = page.TableVa(table), .w = std::min(s.dims[i][0], p.w), .h = std::min(s.dims[i][1], p.h), .s4 = p.pitch,
		                          .compute_ring = compute_ring});
	}
}

} // namespace Picture::Adapters
#endif
