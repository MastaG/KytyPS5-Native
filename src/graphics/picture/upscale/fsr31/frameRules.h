// What FSR 3.1 is told of a frame where the game's own numbers may not do (tests/picture/fsr31RulesTests.cpp).
#pragma once
#include <cmath>
#include <cstdint>

#include "graphics/picture/upscale/wire.h"

namespace Picture::Upscale::Fsr31 {

// Whether the frame lies within the images it was laid out for.
inline bool Fits(const Wire::WireFrame& f, const Wire::WireLayout& layout) {
	const auto within = [](uint32_t w, uint32_t h, const Wire::WireRegion& image) { return w != 0 && h != 0 && w <= image.w && h <= image.h; };
	return within(f.rw, f.rh, layout.r[Wire::kColor]) && within(f.ow, f.oh, layout.r[Wire::kOutput]);
}

// The game's camera when it can be one, else the values the HLX helper uses. FSR takes them for its estimates only.
struct Camera {
	bool  from_game  = false;
	float near_plane = 1e30f, far_plane = 0.1f, fov_y = 1.0f, metres_per_unit = 1.0f;
};
inline Camera CameraOf(const Wire::WireFrame& f) {
	const auto length = [](float v) { return std::isfinite(v) && v > 0; };
	if (!length(f.camera_near) || !length(f.camera_far) || !(f.fov_y > 0 && f.fov_y < 3.14159f)) return {};
	return {true, f.camera_near, f.camera_far, f.fov_y, length(f.meters_per_unit) ? f.meters_per_unit : 1.0f};
}

// Whether FSR 3.1 sharpens, and how much. A game that asks for it with an amount outside 0 to 1 gets none.
struct Sharpening {
	bool  on     = false;
	float amount = 0;
};
inline Sharpening SharpeningOf(const Wire::WireFrame& f) {
	return f.sharpen != 0 && f.sharpness >= 0 && f.sharpness <= 1 ? Sharpening {true, f.sharpness} : Sharpening {};
}

inline float PreExposureOf(const Wire::WireFrame& f) {
	return std::isfinite(f.pre_exposure) && f.pre_exposure > 0 ? f.pre_exposure : 1.0f;
}

} // namespace Picture::Upscale::Fsr31
