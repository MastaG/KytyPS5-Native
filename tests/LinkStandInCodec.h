#ifndef EMULATOR_TESTS_LINKSTANDINCODEC_H_
#define EMULATOR_TESTS_LINKSTANDINCODEC_H_

#include <cstdint>

// What is in the packets of LinkStandInCodec.cpp.
namespace StandIn {

inline constexpr uint32_t MAGIC = 0x4e495453u; // "STIN"

struct Place {
	uint32_t magic = 0;
	uint32_t first = 0; // of the picture's places, row after row
	uint32_t count = 0; // so many follow as they lie in the image: red, green, blue and alpha with 8 bits each, or 10, 10, 10 and 2 in HDR, red lowest
	uint32_t full  = 0; // 1: it was to be coded in 4:4:4. And 2: its colours were said to be HDR's
	uint32_t step  = 0; // pixels from one place to the next, each way; it lies in the middle
};

constexpr uint32_t Count(uint32_t width, uint32_t height, uint32_t step) {
	return ((width + step - 1) / step) * ((height + step - 1) / step);
}

} // namespace StandIn

#endif // EMULATOR_TESTS_LINKSTANDINCODEC_H_
