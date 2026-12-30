#ifndef EMULATOR_SRC_LINK_SERVICE_BC7_H_
#define EMULATOR_SRC_LINK_SERVICE_BC7_H_

#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::LinkService {

inline constexpr size_t BC7_BLOCK_BYTES = 16; // for 4 x 4 pixels

// BC7, the way in which graphics cards keep pictures in blocks, unpacked by the processor: exactly what a graphics card makes of it. Any 16 bytes are a block; the reserved mode gives clear pixels.
// `pixels`: four bytes each (red, green, blue, alpha), the first of four rows that are `row_bytes` apart.
void UnpackBc7(std::span<const uint8_t, BC7_BLOCK_BYTES> block, uint8_t* pixels, size_t row_bytes);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_BC7_H_
