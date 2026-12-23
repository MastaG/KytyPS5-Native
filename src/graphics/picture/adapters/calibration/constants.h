// Reads the constants of a game's TAA at one of its dispatches.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/adapters/calibration/findings.h"

namespace Picture::Adapters::Calibration {

inline constexpr size_t kTableBytes = 1024; // what is read of a table

// The constants of one frame, a list of floats for each block.
using Constants = std::vector<std::vector<float>>;

// The float at `dword` of the block. False: not readable now, or no number.
bool ReadConstant(const uint32_t* ud, uint32_t have, const Block& block, uint32_t dword, float* out);

// All blocks, always of the same sizes: `buffer_bytes` of a buffer, kTableBytes of a table. The part that cannot be read (a table may end
// before) is `missing`. Nothing: no block could be read.
std::optional<Constants> ReadConstants(const uint32_t* ud, uint32_t have, const std::vector<Block>& blocks, uint32_t buffer_bytes, float missing);

} // namespace Picture::Adapters::Calibration
