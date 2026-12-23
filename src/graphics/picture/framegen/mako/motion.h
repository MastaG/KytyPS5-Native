// Where the motion MAKO FG reads comes from, as numbers: the constants of makoFlow.comp, which turns the title's motion vectors or the
// measured ones into the flow tensor, and the sizes that go with them. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen::Mako {

// makoFlow.comp's push constants.
struct FlowConstants {
	uint32_t motion_offset, motion_pitch, depth_offset, depth_pitch; // in 4-byte words of the guide buffer
	int32_t  size[2];                                                // of the guides, and so of the flow tensor
	float    motion_scale[2];                                        // previous position = current + motion * scale, in guide pixels
	float    t;                                                      // the generated frame's time between the two real ones
	uint32_t depth_inverted;
	uint32_t zero_static; // 1: the planes read under the HUD mask hold no motion. 0 here: the mask is empty
	uint32_t pass;        // 1..5
	// Measured motion, behind the tensor's planes; of_on 0: the title's.
	int32_t  of_size[2];  // vectors (blocks)
	float    of_scale[2]; // vectors / flow-tensor size
	float    of_px[2];    // flow-tensor pixels per pixel it was measured at
	uint32_t of_offset;   // in 4-byte words
	uint32_t of_on;
};
static_assert(sizeof(FlowConstants) == 80);
constexpr uint32_t kFlowPasses = 5;

// One plane of the guide buffer, 4 bytes a pixel.
struct GuidePlane {
	uint64_t offset = 0; // bytes
	uint32_t pitch  = 0; // pixels
};
// The title's motion vectors, at t = 0.5. `frames`: how many frames' motion the pair spans; more than one takes the last step's motion
// for each (constant motion assumed).
FlowConstants TitleMotion(GuidePlane motion, GuidePlane depth, Size size, const float (&scale)[2], int frames, bool depth_inverted);

// Optical flow is measured at half the frame's size, one vector per 8x8 block of that size.
Size MeasuredSize(Size frame);
Size VectorGrid(Size measured);
void UseMeasuredMotion(FlowConstants* flow, Size measured, Size grid);

// The flow tensor in 4-byte words: the 8 planes MAKO FG reads, then makoFlow.comp's scratch planes 8..11. Measured vectors follow it.
constexpr uint64_t TensorWords(Size size) { return uint64_t {size.w} * size.h * 12; }

} // namespace Picture::FrameGen::Mako
