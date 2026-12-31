// The numbers of one frame that is to be upscaled, the same for every way a game asks for it (its FSR 3, its TAA, a PSSR packet).
#pragma once
#include <cstdint>

#include "graphics/picture/base/base.h"

namespace Picture::Upscale {

struct FrameNumbers {
	// In render pixels, right and down. The camera's jitter moved the picture by `jitter`: what the texel at p shows lies at p - jitter without it, which is
	// FidelityFX's convention too. The motion image's value times the scale points from a pixel to where it was in the previous frame.
	float jitter[2] {}, motion_scale[2] {};
	// Added to what the motion image holds, before the scale: what takes the camera's jitter out of vectors that hold it. The copies of the image have it in them
	// (adapters/motionInput.h, guideCopy.h), so no upscaler and no frame generator is told.
	float motion_bias[2] {};
	Size  render, output;

	float   frame_ms     = 0;
	float   pre_exposure = 0; // the colours were multiplied by this
	uint8_t reset        = 0; // not 0: nothing of the previous frames belongs to this one

	// The camera, in the convention of the depth image: with inverted depth `near_plane` is the far one.
	float near_plane = 0, far_plane = 0, fov_y = 0;
	float metres_per_unit = 0;

	uint8_t sharpen   = 0; // the game asks FSR 3 to sharpen, this much
	float   sharpness = 0;

	// What the game's pass multiplies its result with: the upscaler's result needs it too.
	float output_scale = 1;
};

} // namespace Picture::Upscale
