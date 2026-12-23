#include "graphics/picture/adapters/calibration/exposure.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Picture::Adapters::Calibration {
namespace {
constexpr size_t kLeastFrames = 8;
constexpr double kAsBright = 0.04, kFollows = 0.06; // how far a ratio is from 1, and a constant from the ratio

// Whether the constant is the ratio in nearly all frames; not when one lacks it. Close to 1 the two limits overlap: there any constant that
// is 1 would do, a weight or a switch. So it has to explain the ratios it follows at least twice as well as no exposure does.
bool Follows(const std::vector<double>& ratios, const std::vector<Constants>& frames, size_t block, size_t dword) {
	size_t hits = 0;
	double off = 0, off_without = 0;
	for (size_t f = 0; f < frames.size(); f++) {
		if (frames[f].size() != frames[0].size() || frames[f][block].size() <= dword) return false;
		const double c = frames[f][block][dword];
		if (!std::isfinite(c) || c <= 0) continue;
		const double by = std::fabs(c / ratios[f] - 1.0);
		if (by >= kFollows) continue; // (a cut or a flash: a few such frames are allowed, and say nothing about the others)
		hits++;
		off += by;
		off_without += std::fabs(1.0 / ratios[f] - 1.0);
	}
	return hits >= frames.size() * 85 / 100 && off * 2 < off_without;
}
} // namespace

std::optional<ExposureFound> FindExposure(const std::vector<double>& ratios, const std::vector<Constants>& frames) {
	const size_t n = ratios.size();
	if (n < kLeastFrames || n != frames.size()) return std::nullopt;
	const auto as_bright = std::count_if(ratios.begin(), ratios.end(), [](double r) { return std::fabs(r - 1.0) < kAsBright; });
	if (static_cast<size_t>(as_bright) >= n * 9 / 10) return ExposureFound {};
	const double mean = std::accumulate(ratios.begin(), ratios.end(), 0.0) / static_cast<double>(n);
	if (!(std::fabs(mean - 1.0) > kAsBright)) return std::nullopt;
	for (size_t b = 0; b < frames[0].size(); b++) {
		for (size_t i = 0; i < frames[0][b].size(); i++) {
			if (Follows(ratios, frames, b, i)) {
				return ExposureFound {.none = false, .block = static_cast<uint32_t>(b), .dword = static_cast<uint32_t>(i)};
			}
		}
	}
	return std::nullopt;
}

} // namespace Picture::Adapters::Calibration
