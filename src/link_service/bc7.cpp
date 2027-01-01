#include "link_service/bc7.h"

#include <array>
#include <bit>
#include <cstring>
#include <utility>

// After the public descriptions of the format: "BC7 Format" and "BC7 Format Mode Reference" of Direct3D 11, and BPTC in the Khronos Data Format Specification. The names in brackets are theirs.
namespace Libs::LinkService {

namespace {

// The bits of a block stand in this order: as many 0 as the mode's number and a 1; then what is below, from left to right; all ends of red, of green, of blue, of alpha; their lowest bits; the indices.
struct Mode {
	uint32_t subsets;   // so many pairs of colours; a pixel lies on the line between the two of its pair
	uint32_t partition; // bits for which pixel belongs to which pair
	uint32_t rotation;  // bits for which colour has changed places with alpha
	uint32_t selector;  // bits for which indices are alpha's
	uint32_t colour;    // bits of an end's red, green and blue
	uint32_t alpha;     // and of its alpha; 0: nothing is clear
	uint32_t lowest;    // bits for each pair that are the lowest of all four: 1 of both ends, 2 one of each [P-bits]
	uint32_t index;     // bits of an index: where on the line a pixel is
	uint32_t index2;    // and of a second one, when alpha has its own
};
constexpr std::array<Mode, 8> MODES {{
    {3, 4, 0, 0, 4, 0, 2, 3, 0},
    {2, 6, 0, 0, 6, 0, 1, 3, 0},
    {3, 6, 0, 0, 5, 0, 0, 2, 0},
    {2, 6, 0, 0, 7, 0, 2, 2, 0},
    {1, 0, 2, 1, 5, 6, 0, 2, 3},
    {1, 0, 2, 0, 7, 8, 0, 2, 2},
    {1, 0, 0, 0, 7, 7, 2, 4, 0},
    {2, 6, 0, 0, 5, 5, 2, 2, 0},
}};

// For each partition the pair of each pixel, the first pixel in the lowest bits: a bit each with two pairs, two bits each with three.
constexpr std::array<uint16_t, 64> OF_TWO {
    0xcccc, 0x8888, 0xeeee, 0xecc8, 0xc880, 0xfeec, 0xfec8, 0xec80, 0xc800, 0xffec, 0xfe80, 0xe800, 0xffe8, 0xff00, 0xfff0, 0xf000, //
    0xf710, 0x008e, 0x7100, 0x08ce, 0x008c, 0x7310, 0x3100, 0x8cce, 0x088c, 0x3110, 0x6666, 0x366c, 0x17e8, 0x0ff0, 0x718e, 0x399c, //
    0xaaaa, 0xf0f0, 0x5a5a, 0x33cc, 0x3c3c, 0x55aa, 0x9696, 0xa55a, 0x73ce, 0x13c8, 0x324c, 0x3bdc, 0x6996, 0xc33c, 0x9966, 0x0660, //
    0x0272, 0x04e4, 0x4e40, 0x2720, 0xc936, 0x936c, 0x39c6, 0x639c, 0x9336, 0x9cc6, 0x817e, 0xe718, 0xccf0, 0x0fcc, 0x7744, 0xee22,
};
constexpr std::array<uint32_t, 64> OF_THREE {
    0xaa685050, 0x6a5a5040, 0x5a5a4200, 0x5450a0a8, 0xa5a50000, 0xa0a05050, 0x5555a0a0, 0x5a5a5050, 0xaa550000, 0xaa555500, 0xaaaa5500, 0x90909090, 0x94949494, 0xa4a4a4a4, 0xa9a59450, 0x2a0a4250, //
    0xa5945040, 0x0a425054, 0xa5a5a500, 0x55a0a0a0, 0xa8a85454, 0x6a6a4040, 0xa4a45000, 0x1a1a0500, 0x0050a4a4, 0xaaa59090, 0x14696914, 0x69691400, 0xa08585a0, 0xaa821414, 0x50a4a450, 0x6a5a0200, //
    0xa9a58000, 0x5090a0a8, 0xa8a09050, 0x24242424, 0x00aa5500, 0x24924924, 0x24499224, 0x50a50a50, 0x500aa550, 0xaaaa4444, 0x66660000, 0xa5a0a5a0, 0x50a050a0, 0x69286928, 0x44aaaa44, 0x66666600, //
    0xaa444444, 0x54a854a8, 0x95809580, 0x96969600, 0xa85454a8, 0x80959580, 0xaa141414, 0x96960000, 0xaaaa1414, 0xa05050a0, 0xa0a5a5a0, 0x96000000, 0x40804080, 0xa9a8a9a8, 0xaaaaaa44, 0x2a4a5254,
};
// One pixel of each pair has an index with a bit less, for its highest is 0 [anchor]: that of the first pair is pixel 0, the others' are these.
constexpr std::array<uint8_t, 64> SHORT_OF_TWO {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,  8,  15, 2,  8,  2,  2,  8,  8,  2,  2, //
    15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,  2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15,
};
constexpr std::array<uint8_t, 64> SHORT_OF_THREE_2ND {
    3, 3,  15, 15, 8, 3,  15, 15, 8,  8, 6,  6, 6,  5,  3,  3,  3, 3,  8, 15, 3, 3, 6, 10, 5, 8,  8, 6,  8,  5,  15, 15, //
    8, 15, 3,  5,  6, 10, 8,  15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5,  5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3,  3,
};
constexpr std::array<uint8_t, 64> SHORT_OF_THREE_3RD {
    15, 8, 8,  3,  15, 15, 3, 8,  15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3,  15, 8,  15, 8,  3,  15, 6,  10, 15, 15, 10, 8, //
    15, 3, 15, 10, 10, 8,  9, 10, 6,  15, 8,  15, 3,  6,  6,  8, 15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8,
};

// How much an index of 2, 3 or 4 bits has of the second colour, in parts of 64.
constexpr std::array<std::array<uint8_t, 16>, 3> SHARES {{
    {0, 21, 43, 64},
    {0, 9, 18, 27, 37, 46, 55, 64},
    {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64},
}};

class Bits {
public:
	explicit Bits(std::span<const uint8_t, BC7_BLOCK_BYTES> block) {
		for (size_t i = 0; i < 8; i++) {
			m_low |= uint64_t {block[i]} << (8 * i);
			m_high |= uint64_t {block[i + 8]} << (8 * i);
		}
	}
	uint32_t Take(uint32_t count) { // 8 at most
		const auto bits = static_cast<uint32_t>(m_low & ((uint64_t {1} << count) - 1));
		if (count != 0) {
			m_low  = m_low >> count | m_high << (64 - count);
			m_high = m_high >> count;
		}
		return bits;
	}

private:
	uint64_t m_low = 0, m_high = 0;
};

} // namespace

void UnpackBc7(std::span<const uint8_t, BC7_BLOCK_BYTES> block, uint8_t* pixels, size_t row_bytes) {
	const auto number = static_cast<uint32_t>(std::countr_zero(block[0]));
	if (number >= MODES.size()) {
		for (size_t y = 0; y < 4; y++) {
			std::memset(pixels + y * row_bytes, 0, 16);
		}
		return;
	}
	const Mode& mode = MODES[number];
	Bits        bits(block);
	(void)bits.Take(number + 1);
	const uint32_t partition = bits.Take(mode.partition);
	const uint32_t rotation  = bits.Take(mode.rotation);
	const uint32_t selector  = bits.Take(mode.selector);

	std::array<std::array<uint32_t, 4>, 6> ends {}; // two for each pair
	for (size_t c = 0; c < 4; c++) {
		for (size_t e = 0; e < size_t {2} * mode.subsets; e++) {
			ends[e][c] = bits.Take(c < 3 ? mode.colour : mode.alpha);
		}
	}
	for (size_t i = 0; i < size_t {mode.subsets} * mode.lowest; i++) {
		const uint32_t lowest = bits.Take(1);
		for (size_t e = i * 2 / mode.lowest; e < (i + 1) * 2 / mode.lowest; e++) {
			for (auto& value: ends[e]) {
				value = value << 1u | lowest;
			}
		}
	}
	for (auto& end: ends) {
		for (size_t c = 0; c < 4; c++) { // to 8 bits: what is missing below is the same as above
			const uint32_t there = (c < 3 ? mode.colour : mode.alpha) + (mode.lowest != 0 ? 1 : 0);
			const uint32_t high  = end[c] << (8 - there);
			end[c]               = c == 3 && mode.alpha == 0 ? 255 : high | high >> there;
		}
	}

	const auto pair_of = [&](uint32_t pixel) { return mode.subsets == 1 ? 0 : mode.subsets == 2 ? OF_TWO[partition] >> pixel & 1u : OF_THREE[partition] >> 2 * pixel & 3u; };
	const auto is_short = [&](uint32_t pixel) {
		return pixel == 0 || (mode.subsets == 2 && pixel == SHORT_OF_TWO[partition]) || (mode.subsets == 3 && (pixel == SHORT_OF_THREE_2ND[partition] || pixel == SHORT_OF_THREE_3RD[partition]));
	};
	std::array<uint8_t, 16> of_colour {}; // the second end's share in each pixel
	std::array<uint8_t, 16> of_alpha {};
	for (uint32_t i = 0; i < 16; i++) {
		of_colour[i] = of_alpha[i] = SHARES[mode.index - 2][bits.Take(mode.index - (is_short(i) ? 1 : 0))];
	}
	if (mode.index2 != 0) {
		for (uint32_t i = 0; i < 16; i++) {
			of_alpha[i] = SHARES[mode.index2 - 2][bits.Take(mode.index2 - (i == 0 ? 1 : 0))];
		}
		if (selector != 0) {
			std::swap(of_colour, of_alpha);
		}
	}
	for (uint32_t i = 0; i < 16; i++) {
		const size_t pair  = pair_of(i);
		uint8_t*     pixel = pixels + i / 4 * row_bytes + size_t {i % 4} * 4;
		for (size_t c = 0; c < 4; c++) {
			const uint32_t share = c < 3 ? of_colour[i] : of_alpha[i];
			pixel[c]             = static_cast<uint8_t>(((64 - share) * ends[2 * pair][c] + share * ends[2 * pair + 1][c] + 32) >> 6u);
		}
		if (rotation != 0) {
			std::swap(pixel[rotation - 1], pixel[3]);
		}
	}
}

} // namespace Libs::LinkService
