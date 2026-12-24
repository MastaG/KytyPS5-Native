// The motion check's numbers and its pairing of frames, without Vulkan (the check itself: motionCheck.h, fgMvCheck.comp).
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen::Fsr3 {

// The shader's push constants, in its order; what each one does is written there. The values were tuned offline on frame dumps of PPSA01341
// (fast pans with motion blur, a followed character, slow walking): the HUD and the followed character are zeroed, and about 0.2 % of the
// background is touched in fast pans.
struct CheckNumbers {
	float   mv_scale[2] {};
	int32_t size[2] {};
	float   min_px = 1.5f, ratio = 0.2f, floor_err = 0.02f, k_zero = 0.3f, frac = 0.5f, depth_tol = 0.15f;
	int32_t prev_valid = 0, pass = 0;
	float   refine_floor = 0.01f, refine_ratio = 0.35f, refine_cost = 0.001f;
	int32_t refine_range = 6;
	float   con_min = 0.01f, k_mv = 0.8f, refine_k = 1.2f, refine_max = 24.0f;
};
static_assert(sizeof(CheckNumbers) == 80);

constexpr uint32_t CheckGroups(uint32_t pixels) { return (pixels + 7u) / 8u; } // of 8x8 pixels, the last one part empty

// The check compares a frame with the one before it, both at the guides' size, in two images used in turn.
class FramePair {
public:
	int  Current() const { return current; } // the image this frame goes into
	// Whether the other image holds the frame right before this one: not after a pause, a skipped frame or the images' making.
	bool Follows(uint64_t frame) const { return held[1 - current] != 0 && held[1 - current] + 1 == frame; }
	void Done(uint64_t frame) {
		held[current] = frame;
		current       = 1 - current;
	}
	void Forget() { held[0] = held[1] = 0; } // the images are gone

private:
	uint64_t held[2] {}; // the frame in each image; 0: none
	int      current = 0;
};

} // namespace Picture::FrameGen::Fsr3
