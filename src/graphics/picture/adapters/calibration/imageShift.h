// How far the picture moved between two jittered frames, to a fraction of a pixel, with what its objects did taken out: the change of the jitter.
#pragma once
#include <cstdint>
#include <optional>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Calibration {

struct Shift {
	double   dx = 0, dy = 0; // render pixels, right and down
	uint32_t n  = 0;         // pixels it was taken from
};

// Two frames' brightness and the later one's motion vectors, all `size` with rows `pitch` elements apart; one element stands for
// `factor` x `factor` render pixels. A vector is two floats.
struct FramePair {
	const float* before = nullptr;
	const float* after  = nullptr;
	const float* motion = nullptr;
	Size         size;
	uint32_t     pitch = 0, factor = 1;
};

// Taken where nothing moves: no component of a vector above `still`, in the vectors' own unit. Nothing: too few such pixels, or no detail to
// tell a direction from.
std::optional<Shift> ShiftWhereStill(const FramePair&, float still);
// Taken everywhere: the frame before is first moved by the vectors, a pixel's place in it being its own plus v * (kx, ky) elements. Vectors
// above `most` elements and the edges of moving things are left out.
std::optional<Shift> ShiftAfterMotion(const FramePair&, double kx, double ky, double most);

} // namespace Picture::Adapters::Calibration
