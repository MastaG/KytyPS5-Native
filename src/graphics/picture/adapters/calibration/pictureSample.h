// What the calibration takes from one frame's guide planes (framegen/guideLayout.h) while the GPU's memory is mapped for reading.
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Calibration {

// The planes as they lie in memory, rows `pitch` elements apart. `factor`: render pixels to an element, each way.
struct GuidePlanes {
	uint64_t        frame  = 0;       // its number: consecutive frames have consecutive ones
	const float*    input  = nullptr; // brightness of the TAA's colour input ...
	const float*    output = nullptr; // ... and of what it wrote, at a scale of its own
	const float*    depth  = nullptr;
	const uint32_t* motion = nullptr; // two halves each
	Size            input_size, output_size, depth_size, motion_size;
	uint32_t        pitch = 0, factor = 1;
	Size            render;
};

struct PictureSample {
	uint64_t            frame      = 0;
	double              input_mean = 0, output_mean = 0;
	std::vector<float>  input {}, motion {}; // copies; motion has two floats an element
	Size                size;          // of `input`
	uint32_t            pitch = 0, factor = 1;
	Size                render;
	std::optional<bool> depth_inverted {}; // when this frame says so clearly
};
PictureSample SampleOf(const GuidePlanes&);

// Reversed Z has its far plane at 0, and most of a frame is far away: true when most values lie near 0, false when they lie near 1.
std::optional<bool> DepthInverted(const float* depth, size_t n);

} // namespace Picture::Adapters::Calibration
