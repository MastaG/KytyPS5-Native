// Fills an upscaler's motion image from what the game's pass had for motion.
#pragma once
#include <cstdint>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/motionReconstruct.h"

namespace Picture::Adapters {

struct MotionTarget {
	const Gpu::Texture&     image;
	const Gpu::LinearPlane& plane; // its format and pitch
	Size                    size;  // written, from the top left
};
// A copy through the table `copy`; or, with `rebuild`, the complete motion of a frame whose motion image is the velocity of moving objects only
// (gpu/motionReconstruct.h), through the table `rebuilt`, an entry of SetId::Mv or EarlyMv. That is the table too for a copy that takes the camera's jitter out of
// the vectors (Upscale::FrameNumbers::motion_bias).
void EmitMotionInput(Gpu::Words& out, const Gpu::ControlPage& page, const CapturedFrame& frame, const MotionTarget& to, Gpu::TableRef copy, Gpu::TableRef rebuilt,
                     const Gpu::MotionReconstruct::Params* rebuild, bool compute_ring);

} // namespace Picture::Adapters
