#include "graphics/picture/adapters/calibration/luminance.h"

#if defined(__linux__)
namespace Picture::Adapters::Calibration {

void EmitLuminance(Gpu::Words& out, const Gpu::ControlPage& page, uint32_t table, const Gpu::Texture& image, const Gpu::LinearPlane& plane, uint64_t plane_va,
                   Size written, uint32_t factor, bool compute_ring) {
	volatile uint32_t* words = page.Table(Gpu::SetId::Cal, table);
	Gpu::WriteImages(words, {&image});
	const auto buffer = Gpu::BufferWords(plane_va, plane);
	for (unsigned i = 0; i < 4; i++) words[8 + i] = buffer[i];
	Gpu::Dispatch(out, page, {.program = Gpu::ProgramId::CalLuma, .table_va = page.TableVa(Gpu::SetId::Cal, table), .w = written.w, .h = written.h,
	                          .s4 = plane.pitch, .s5 = factor, .compute_ring = compute_ring});
}

} // namespace Picture::Adapters::Calibration
#endif
