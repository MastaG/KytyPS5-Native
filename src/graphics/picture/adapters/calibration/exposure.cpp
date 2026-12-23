#include "graphics/picture/adapters/calibration/exposure.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Picture::Adapters::Calibration {
namespace {
constexpr size_t kLeastFrames = 8;
constexpr double kAsBright = 0.04, kFollows = 0.06; // how far a ratio is from 1, and a constant from the ratio

// The frames in which the constant is the ratio; none when a frame lacks it.
size_t FramesFollowed(const std::vector<double>& ratios, const std::vector<Constants>& frames, size_t block, size_t dword) {
	size_t hits = 0;
	for (size_t f = 0; f < frames.size(); f++) {
		if (frames[f].size() != frames[0].size() || frames[f][block].size() <= dword) return 0;
		const double c = frames[f][block][dword];
		if (std::isfinite(c) && c > 0 && std::fabs(c / ratios[f] - 1.0) < kFollows) hits++;
	}
	return hits;
}
} // namespace

std::optional<ExposureFound> FindExposure(const std::vector<double>& ratios, const std::vector<Constants>& frames) {
	const size_t n = ratios.size();
	if (n < kLeastFrames || n != frames.size()) return std::nullopt;
	const auto as_bright = std::count_if(ratios.begin(), ratios.end(), [](double r) { return std::fabs(r - 1.0) < kAsBright; });
	if (static_cast<size_t>(as_bright) >= n * 9 / 10) return ExposureFound {};
	const double mean = std::accumulate(ratios.begin(), ratios.end(), 0.0) / static_cast<double>(n);
	if (!(std::fabs(mean - 1.0) > kAsBright)) return std::nullopt; // (a constant 1 would follow it)
	for (size_t b = 0; b < frames[0].size(); b++) {
		for (size_t i = 0; i < frames[0][b].size(); i++) {
			if (FramesFollowed(ratios, frames, b, i) >= n * 85 / 100) {
				return ExposureFound {.none = false, .block = static_cast<uint32_t>(b), .dword = static_cast<uint32_t>(i)};
			}
		}
	}
	return std::nullopt;
}

} // namespace Picture::Adapters::Calibration
