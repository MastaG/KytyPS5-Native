// What cannot be read off a game's TAA shader but only off its pictures and constants while it runs: which constants are its jitter and its
// exposure, what its motion vectors mean, which way its depth runs. measurement.h finds it out.
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Calibration {

// What a length on the screen is counted in: render pixels, parts of the image (0..1), or parts of clip space (-1..1).
enum class Units { Pixels, Uv, Ndc };

// How a stored motion vector is meant: the pixel's place in the previous frame minus its place in this one is v * (ScaleX, ScaleY), in render
// pixels.
struct Convention {
	int                  sx = -1, sy = -1;
	Units                units = Units::Uv;
	[[nodiscard]] double UnitX(uint32_t w) const { return units == Units::Uv ? w : units == Units::Ndc ? w * 0.5 : 1.0; }
	[[nodiscard]] double UnitY(uint32_t h) const { return units == Units::Uv ? h : units == Units::Ndc ? h * 0.5 : 1.0; }
	[[nodiscard]] double ScaleX(uint32_t w) const { return sx * UnitX(w); }
	[[nodiscard]] double ScaleY(uint32_t h) const { return sy * UnitY(h); }
};

// One block of constants that the TAA reads: a buffer, whose descriptor is at the end of the path, or a table that begins there.
struct Block {
	bool      buffer = false;
	Gpu::Path path;
};

struct Findings {
	Block    jitter;
	uint32_t jitter_x = 0, jitter_y = 1; // the two dwords in it
	Units    jitter_units = Units::Uv;
	// Not 0: the jitter was measured in the picture. Render pixels for each unit of the constant, with its sign.
	double jitter_kx = 0, jitter_ky = 0;
	struct Exposure {
		Block    block;
		uint32_t dword = 0;
	};
	std::optional<Exposure> exposure; // the TAA multiplies its result with it; none: it does not
	Convention              motion;
	bool                    depth_inverted = true; // reversed Z
};

// The creation flags (upscale/convention.h) of an upscaler for such a TAA: its colours are HDR and not exposed yet, its render size may
// change, and reversed Z is taken as infinite. `linear_depth`: the images hold view depth, which Kyty hands on as reversed Z.
uint32_t CreationFlags(const Findings&, bool linear_depth);

} // namespace Picture::Adapters::Calibration
