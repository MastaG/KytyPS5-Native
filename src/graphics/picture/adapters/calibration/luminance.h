// The brightness of an image as a plane the CPU can read, for the calibration: the program cal_luma.s.
#pragma once
#include <cstdint>

#include "graphics/picture/gpu/emit.h"

namespace Picture::Adapters::Calibration {

// One table of SetId::Cal at `table`, and one dispatch. Each element of the plane at `plane_va` gets the brightness at the centre of its
// `factor` x `factor` pixels; `written` elements of it, from the top left. `plane` is that of the whole buffer part (32_FLOAT).
void EmitLuminance(Gpu::Words& out, const Gpu::ControlPage& page, uint32_t table, const Gpu::Texture& image, const Gpu::LinearPlane& plane, uint64_t plane_va,
                   Size written, uint32_t factor, bool compute_ring);

} // namespace Picture::Adapters::Calibration
