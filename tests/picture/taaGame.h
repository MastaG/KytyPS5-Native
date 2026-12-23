// A made-up game for the tests of the calibration and of the TAA: a textured scene, a camera, a jitter, and constants.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

#include "graphics/picture/adapters/calibration/constants.h"
#include "graphics/picture/base/base.h"

namespace PictureTests {

inline double Halton(int i, int base) {
	double f = 1, r = 0;
	for (; i > 0; i /= base) {
		f /= base;
		r += f * (i % base);
	}
	return r;
}
struct Offset {
	double x = 0, y = 0;
};
inline Offset JitterOf(int frame) { // render pixels, eight that repeat
	return {Halton(frame % 8 + 1, 2) - 0.5, Halton(frame % 8 + 1, 3) - 0.5};
}

inline double Scene(double x, double y) {
	return 0.6 + 0.25 * std::sin(x * 0.11 + y * 0.03) + 0.2 * std::cos(y * 0.13 - x * 0.05) + 0.1 * std::sin(x * 0.31) * std::cos(y * 0.27);
}
inline constexpr Picture::Size kPlane {320, 200};
// The scene as seen from `camera`, one value a plane element.
inline std::vector<float> Seen(Offset camera, double brightness = 1.0) {
	std::vector<float> out;
	for (uint32_t y = 0; y < kPlane.h; y++) {
		for (uint32_t x = 0; x < kPlane.w; x++) out.push_back(static_cast<float>(Scene(x + camera.x, y + camera.y) * brightness));
	}
	return out;
}

// Two blocks of constants. Block 0: a counter (3), a constant (7), noise (20), the jitter at 112 and 113 as `by` times pixels; block 1: the
// exposure (2), else ones.
struct ConstantsOf {
	Offset by {1, 1};
	double exposure = 1.0;
	Picture::Adapters::Calibration::Constants operator()(int frame) const {
		std::vector<float> a(160, 0.0f), b(16, 1.0f);
		a[3]              = static_cast<float>(frame);
		a[7]              = 0.25f;
		a[20]             = static_cast<float>(std::fmod(frame * 7919.0 * 0.6180339, 200.0) - 100.0);
		const auto jitter = JitterOf(frame);
		a[112]            = static_cast<float>(jitter.x * by.x);
		a[113]            = static_cast<float>(jitter.y * by.y);
		b[2]              = static_cast<float>(exposure);
		return {a, b};
	}
};

// Motion vectors that say `v` everywhere.
inline std::vector<float> Motion(Offset v) {
	std::vector<float> out;
	for (size_t i = 0; i < static_cast<size_t>(kPlane.w) * kPlane.h; i++) {
		out.push_back(static_cast<float>(v.x));
		out.push_back(static_cast<float>(v.y));
	}
	return out;
}

struct Pointer { // a guest address in two registers
	uint32_t lo, hi;
	explicit Pointer(const void* p): lo(static_cast<uint32_t>(reinterpret_cast<uint64_t>(p))), hi(static_cast<uint32_t>(reinterpret_cast<uint64_t>(p) >> 32u)) {}
};

} // namespace PictureTests
