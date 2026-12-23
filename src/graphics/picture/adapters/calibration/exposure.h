// Whether a TAA multiplies its result with an exposure, and which of its constants that is.
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/adapters/calibration/constants.h"

namespace Picture::Adapters::Calibration {

struct ExposureFound {
	bool     none  = true; // what it writes is as bright as what it reads
	uint32_t block = 0, dword = 0;
};
// ratios[i]: how much brighter the output of frame i is than its input. Nothing: too few frames, or a ratio that no constant follows.
std::optional<ExposureFound> FindExposure(const std::vector<double>& ratios, const std::vector<Constants>& frames);

} // namespace Picture::Adapters::Calibration
