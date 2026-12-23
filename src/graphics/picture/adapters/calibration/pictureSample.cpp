#include "graphics/picture/adapters/calibration/pictureSample.h"

#include <cmath>
#include <cstddef>

namespace Picture::Adapters::Calibration {
namespace {
// Over every second element each way.
double Mean(const float* plane, Size size, uint32_t pitch) {
	double sum = 0;
	size_t n   = 0;
	for (uint32_t y = 0; y < size.h; y += 2) {
		for (uint32_t x = 0; x < size.w; x += 2) {
			const float v = plane[static_cast<size_t>(y) * pitch + x];
			if (!std::isfinite(v) || v < 0.0f || v >= 65504.0f) continue; // (65504: the largest half)
			sum += v;
			n++;
		}
	}
	return n > 0 ? sum / static_cast<double>(n) : 0.0;
}
std::vector<float> Rows(const float* plane, Size size, uint32_t pitch) { // without what lies between them
	std::vector<float> out;
	out.reserve(static_cast<size_t>(size.w) * size.h);
	for (uint32_t y = 0; y < size.h; y++) {
		const float* row = plane + static_cast<size_t>(y) * pitch;
		out.insert(out.end(), row, row + size.w);
	}
	return out;
}
std::vector<float> Halves(const uint32_t* plane, size_t n) {
	std::vector<float> out(n * 2);
	for (size_t i = 0; i < n; i++) {
		out[i * 2]     = HalfToFloat(static_cast<uint16_t>(plane[i] & 0xffffu));
		out[i * 2 + 1] = HalfToFloat(static_cast<uint16_t>(plane[i] >> 16u));
	}
	return out;
}
} // namespace

std::optional<bool> DepthInverted(const float* depth, size_t n) {
	size_t low = 0, high = 0, valid = 0;
	for (size_t i = 0; i < n; i += 7) {
		const float d = depth[i];
		if (!std::isfinite(d) || d < 0.0f || d > 1.0f) continue;
		valid++;
		low += d < 0.1f ? 1 : 0;
		high += d > 0.9f ? 1 : 0;
	}
	if (valid < 1000) return std::nullopt;
	if (low > high * 3 && low > valid / 3) return true;
	if (high > low * 3 && high > valid / 3) return false;
	return std::nullopt;
}

PictureSample SampleOf(const GuidePlanes& g) {
	PictureSample s {.frame = g.frame, .size = g.input_size, .pitch = g.pitch, .factor = g.factor, .render = g.render};
	s.input_mean     = Mean(g.input, g.input_size, g.pitch);
	s.output_mean    = Mean(g.output, g.output_size, g.pitch);
	s.input          = std::vector<float>(g.input, g.input + static_cast<size_t>(g.pitch) * g.input_size.h);
	s.motion         = Halves(g.motion, static_cast<size_t>(g.pitch) * g.motion_size.h);
	const auto depth = Rows(g.depth, g.depth_size, g.pitch);
	s.depth_inverted = DepthInverted(depth.data(), depth.size());
	return s;
}

} // namespace Picture::Adapters::Calibration
