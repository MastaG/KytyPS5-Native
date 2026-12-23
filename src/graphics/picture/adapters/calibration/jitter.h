// Which constants of a TAA are its jitter: found among the constants alone, or by what the picture does.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/adapters/calibration/constants.h"
#include "graphics/picture/adapters/calibration/imageShift.h"

namespace Picture::Adapters::Calibration {

// From the constants alone: two neighbours that change nearly every frame, come back to the same few values, are centred on zero and as large
// as a jitter in one of the units. Needs 16 frames.
struct JitterFound {
	uint32_t block = 0, dword = 0; // the first of the two
	Units    units = Units::Pixels;
};
std::optional<JitterFound> FindJitter(const std::vector<Constants>& frames, Size render);

// By the picture, for a TAA that reads no jitter but only weights made from it: two constants whose change from one frame to the next is the
// displacement of the picture (imageShift.h).
struct JitterFit {
	uint32_t             block = 0, x = 0, y = 0; // the dwords
	double               kx = 0, ky = 0;          // render pixels for each unit of the constant, with its sign
	double               rx = 0, ry = 0;          // the correlation of the two changes
	int                  pairs = 0;               // frame pairs it was taken from
	double               max_x = 0, max_y = 0;    // the largest values seen
	double               fit_kx = 0, fit_ky = 0;  // kx, ky before they were set to the unit they are near
	[[nodiscard]] double Score() const { return std::min(std::fabs(rx), std::fabs(ry)); }
};
// before[i], after[i]: the constants of the two frames that shifts[i] lies between. The best five, best first.
std::vector<JitterFit> FitJitter(const std::vector<Constants>& before, const std::vector<Constants>& after, const std::vector<Shift>& shifts, Size render);

} // namespace Picture::Adapters::Calibration
