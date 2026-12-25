#pragma once

// ATRAC9 vibration blocks: block configurations 6 (one channel) and 7 (two), the streams titles play on the controller's
// actuators. They share the transform and the scale of ATRAC9's sound blocks and nothing else: LibAtrac9 has no decoder for
// them, and read as mono blocks they end in an error or in noise.
//
// Written from a description of the format. The format was learned from vgmstream (ISC licence, commit cd98dc33, whose
// authors credit Thealexbarney's LibAtrac9); no code of either is in here.
//
// A superframe holds 1, 2 or 4 frames back to back, each as long as its blocks turn out to be, and padding. A frame is a
// block per channel, each ending on a byte. A block, most significant bit first:
//   1 bit   0 in a superframe's first frame, 1 in the later ones
//   1 bit   meaning not known, no effect
//   1 bit   the word indexes take 2 bits (1) or 3 (0)
//   4 bits  units - 1; a unit is two neighbouring coefficients
//   5 bits  a unit: its scale index s
//   2 or 3  a unit: its word index w - 1
//   a unit's two quantised coefficients q: w 1 to 3 one code word for both, 4 to 6 one for each, 7 and 8 w + 1 bits each
// A coefficient is q * 2^(s - 15) * 2 / (2^(w + 1) - 1), in 16-bit sample range after the transform.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <span>

extern "C" {
#include "error_codes.h"
#include "libatrac9.h"
}

namespace Libs::Audio::Ajm {

class At9VibrationDecoder {
public:
	static constexpr uint32_t kMaxChannels = 2;
	static constexpr uint32_t kMaxSamples  = 256; // a frame's, a channel
	static constexpr uint32_t kMaxUnits    = 16;

	// Whether ATRAC9 config data names vibration blocks.
	[[nodiscard]] static bool Is(const uint8_t* config) { return config[0] == 0xfe && ((config[1] >> 1u) & 7u) >= 6u; }

	// The stream's properties, or an At9Status. As LibAtrac9 does: the three reserved bits are not looked at, and a frame may
	// take all of the 2048 bytes its field can name. The padding behind a superframe's last frame is not looked at either.
	static int Info(const uint8_t* config, Atrac9CodecInfo* info) {
		const uint32_t rate  = config[1] >> 4u;
		const uint32_t bytes = (static_cast<uint32_t>(config[2]) << 3u | config[3] >> 5u) + 1u; // a frame's, on average
		const uint32_t index = (config[3] >> 3u) & 3u;
		if (!Is(config) || (config[1] & 1u) != 0 || (rate != 1u && rate != 4u && rate != 7u) || index == 3u) {
			return static_cast<int>(ERR_BAD_CONFIG_DATA);
		}
		*info                    = {};
		info->channelConfigIndex = (config[1] >> 1u) & 7;
		info->channels           = info->channelConfigIndex - 5;
		info->samplingRate       = rate == 1u ? 12000 : rate == 4u ? 24000 : 48000;
		info->frameSamples       = rate == 1u ? 64 : rate == 4u ? 128 : 256;
		info->framesInSuperframe = 1 << index;
		info->superframeSize     = static_cast<int>(bytes << index);
		info->wlength            = 16;
		std::memcpy(info->configData, config, ATRAC9_CONFIG_DATA_SIZE);
		return 0;
	}

	int Init(const uint8_t* config) {
		*this = {};
		return Info(config, &m_info);
	}
	[[nodiscard]] const Atrac9CodecInfo& GetInfo() const { return m_info; }

	// Decodes the next frame at `input`, which holds the rest of its superframe, into Samples. Returns an At9Status; `used`:
	// the bytes of its blocks, without the padding behind a superframe's last frame. A frame that is refused changes nothing.
	int Decode(const uint8_t* input, int* used) {
		std::array<Block, kMaxChannels> blocks;
		Bits                            bits {input, static_cast<uint32_t>(m_info.superframeSize) - m_bytes};
		const auto                      channels = static_cast<uint32_t>(m_info.channels);
		for (uint32_t c = 0; c < channels; c++) {
			if (const int status = Read(&bits, &blocks[c]); status != 0) {
				return status;
			}
		}
		for (uint32_t c = 0; c < channels; c++) {
			Transform(blocks[c], c);
		}
		*used = static_cast<int>(bits.at / 8u);
		m_bytes += bits.at / 8u;
		if (++m_frame == static_cast<uint32_t>(m_info.framesInSuperframe)) {
			m_frame = m_bytes = 0;
		}
		return 0;
	}

	// The frame's samples of a channel, in 16-bit range, not clipped.
	[[nodiscard]] std::span<const float> Samples(uint32_t channel) const {
		return std::span(m_out[channel]).first(static_cast<size_t>(m_info.frameSamples));
	}

private:
	struct Bits {
		const uint8_t* data;
		uint32_t       bytes;
		uint32_t       at = 0; // in bits

		// The next n bits (at most 16), zeros behind the end, without taking them.
		[[nodiscard]] uint32_t Peek(uint32_t n) const {
			uint32_t v = 0;
			for (uint32_t k = 0; k < 3; k++) {
				const uint32_t byte = at / 8u + k;
				v                   = v << 8u | (byte < bytes ? data[byte] : 0u);
			}
			return v >> (24u - at % 8u - n) & ((1u << n) - 1u);
		}
		uint32_t Take(uint32_t n) {
			const uint32_t v = Peek(n);
			at += n;
			return v;
		}
		[[nodiscard]] bool Past() const { return at > bytes * 8u; }
	};
	struct Block {
		uint32_t                         units = 0;
		std::array<float, 2 * kMaxUnits> x {}; // its coefficients
	};
	struct Code {
		uint8_t  length;
		uint16_t word;
		int8_t   first, second; // word indexes 4 to 6: `first` alone
	};
	static constexpr uint32_t kCodeBits = 10; // the longest

	int Read(Bits* bits, Block* block) const {
		if (bits->Take(1) != (m_frame == 0 ? 0u : 1u)) {
			return static_cast<int>(ERR_UNPACK_SUPERFRAME_FLAG_INVALID);
		}
		(void)bits->Take(1);
		const uint32_t index_bits = bits->Take(1) != 0 ? 2u : 3u;
		block->units              = bits->Take(4) + 1u;
		std::array<uint32_t, kMaxUnits> scale {}, word {};
		for (uint32_t u = 0; u < block->units; u++) {
			scale[u] = bits->Take(5);
		}
		for (uint32_t u = 0; u < block->units; u++) {
			word[u] = bits->Take(index_bits) + 1u;
		}
		for (uint32_t u = 0; u < block->units; u++) {
			const uint32_t w = word[u];
			int            q[2];
			if (w <= 3) {
				const Code& code = Codes(w)[bits->Peek(kCodeBits)];
				bits->at += code.length;
				q[0] = code.first;
				q[1] = code.second;
			} else {
				for (int& value: q) {
					if (w <= 6) {
						const Code& code = Codes(w)[bits->Peek(kCodeBits)];
						bits->at += code.length;
						value = code.first;
					} else {
						value = static_cast<int>(bits->Take(w + 1u));
						value -= value >> w << (w + 1u); // two's complement
					}
				}
			}
			const float step = std::ldexp(2.0f / static_cast<float>((2u << w) - 1u), static_cast<int>(scale[u]) - 15);
			block->x[2 * u]     = static_cast<float>(q[0]) * step;
			block->x[2 * u + 1] = static_cast<float>(q[1]) * step;
		}
		bits->at = (bits->at + 7u) & ~7u;
		return bits->Past() ? static_cast<int>(ERR_UNPACK_BAND_PARAMS_INVALID) : 0;
	}

	// The inverse MDCT of N = frameSamples coefficients, of which at most 32 are not zero, windowed and added to what the frame
	// before left: for t in [0, 2N), window(t) * sum over k of x[k] * cos(pi / N * (t + 1/2 + N/2) * (k + 1/2)).
	void Transform(const Block& block, uint32_t channel) {
		const auto   n    = static_cast<uint32_t>(m_info.frameSamples);
		const Basis& base = BasisOf(n);
		std::array<float, 2 * kMaxSamples> sum {};
		for (uint32_t k = 0; k < 2u * block.units; k++) {
			const float  x      = block.x[k];
			const float* column = base.column[k].data();
			for (uint32_t t = 0; t < 2u * n; t++) {
				sum[t] += x * column[t];
			}
		}
		for (uint32_t t = 0; t < n; t++) {
			m_out[channel][t]  = m_held[channel][t] + sum[t];
			m_held[channel][t] = sum[n + t];
		}
	}

	// The transform's cosines times its window. The window belongs to an encoder's h(t) = (1 - cos(pi * (t + 1/2) / N)) / 2, not
	// to the usual sine: h(t) / (h(t)^2 + h(N - 1 - t)^2), and the second half is the first one mirrored.
	struct Basis {
		std::array<std::array<float, 2 * kMaxSamples>, 2 * kMaxUnits> column {};
		explicit Basis(uint32_t n) {
			const double step = std::numbers::pi / n;
			const auto   half = [&](uint32_t t) { return (1.0 - std::cos(step * (t + 0.5))) / 2.0; };
			for (uint32_t t = 0; t < 2u * n; t++) {
				const uint32_t m = t < n ? t : 2u * n - 1u - t;
				const double   a = half(m), b = half(n - 1u - m);
				for (uint32_t k = 0; k < column.size(); k++) {
					column[k][t] = static_cast<float>(a / (a * a + b * b) * std::cos(step * (t + 0.5 + n / 2.0) * (k + 0.5)));
				}
			}
		}
	};
	static const Basis& BasisOf(uint32_t n) {
		static const Basis b64(64), b128(128), b256(256);
		return n == 64 ? b64 : n == 128 ? b128 : b256;
	}

	// The code word at the front of kCodeBits bits, for word index w (1 to 6).
	using CodeTable = std::array<Code, 1u << kCodeBits>;
	static const CodeTable& Codes(uint32_t w) {
		static const std::array<CodeTable, 6> tables = [] {
			std::array<CodeTable, 6> all {};
			for (uint32_t t = 0; t < all.size(); t++) {
				for (uint32_t i = kFirstCode[t]; i < kFirstCode[t + 1]; i++) {
					const uint32_t rest = kCodeBits - kCodes[i].length;
					std::fill_n(all[t].begin() + (kCodes[i].word << rest), 1u << rest, kCodes[i]);
				}
			}
			return all;
		}();
		return tables[w - 1u];
	}

	Atrac9CodecInfo                                              m_info {};
	uint32_t                                                     m_frame = 0, m_bytes = 0; // in the superframe
	std::array<std::array<float, kMaxSamples>, kMaxChannels> m_out {}, m_held {};

	// {length, code word, value or values}; the codes of word index w are [kFirstCode[w - 1], kFirstCode[w]). Each set is
	// complete: every bit pattern begins with one of its words. For w 1 to 3 there is none for two small values, as (0, 0).
	static constexpr std::array<uint32_t, 7> kFirstCode {0, 8, 48, 224, 255, 318, 445};
	// clang-format off
	static constexpr std::array<Code, 445> kCodes {{
	    {2, 0, 1, 0}, {2, 2, -1, 0}, {3, 2, 1, 1}, {3, 3, -1, -1}, {4, 12, 1, -1}, {4, 13, -1, 1}, {4, 14, 0, 1},
	    {4, 15, 0, -1}, {4, 8, 2, 0}, {4, 9, -2, 0}, {5, 0, 1, -3}, {5, 2, -3, 2}, {5, 3, -1, 2}, {5, 4, -3, -1},
	    {5, 5, 3, -2}, {5, 6, 1, -2}, {5, 8, -2, -1}, {5, 9, -2, 2}, {5, 10, 3, 1}, {5, 11, 0, 3}, {5, 12, 0, -3},
	    {5, 13, 2, 1}, {5, 14, 2, -2}, {5, 22, 0, -2}, {5, 24, 0, 2}, {5, 25, -2, 1}, {5, 26, 3, -1}, {5, 27, -3, 0},
	    {5, 29, 2, -1}, {5, 30, 3, 0}, {5, 31, -3, 1}, {6, 3, 2, 3}, {6, 14, -2, -3}, {6, 15, -3, -2}, {6, 30, 3, 2},
	    {6, 31, -1, -3}, {6, 40, 2, -3}, {6, 41, 1, 3}, {6, 42, 2, 2}, {6, 43, -2, -2}, {6, 46, -2, 3}, {6, 47, -1, -2},
	    {6, 56, -1, 3}, {6, 57, 1, 2}, {8, 8, -3, 3}, {8, 9, 3, -3}, {8, 10, 3, 3}, {8, 11, -3, -3}, {4, 0, 4, -1},
	    {4, 5, -4, 1}, {5, 22, -5, 0}, {5, 26, 5, 0}, {5, 28, -4, 0}, {5, 30, 4, 0}, {6, 4, -4, -3}, {6, 10, -5, -2},
	    {6, 12, 6, 3}, {6, 15, 5, 2}, {6, 35, -5, -3}, {6, 50, 5, 3}, {7, 10, -5, 2}, {7, 11, 5, -3}, {7, 13, -6, -5},
	    {7, 15, 7, 2}, {7, 16, 5, 4}, {7, 23, -7, -1}, {7, 27, -5, 3}, {7, 33, -6, 1}, {7, 34, -7, -4}, {7, 37, -7, -3},
	    {7, 39, -7, 0}, {7, 49, -5, 1}, {7, 50, 7, 1}, {7, 51, -6, -4}, {7, 55, 7, 0}, {7, 56, 7, 4}, {7, 58, 6, -1},
	    {7, 65, 5, -1}, {7, 69, -6, 0}, {7, 74, 6, 4}, {7, 76, 6, 1}, {7, 78, -6, -2}, {7, 81, -6, -1}, {7, 82, 6, 0},
	    {7, 86, -4, -1}, {7, 87, 4, 1}, {7, 92, -5, -1}, {7, 95, 6, 2}, {7, 97, 7, 3}, {7, 103, 5, 1}, {7, 109, -4, -2},
	    {7, 111, 4, 3}, {7, 116, -6, -3}, {7, 126, 4, 2}, {8, 24, 1, -4}, {8, 25, 2, -6}, {8, 28, -5, -6},
	    {8, 29, -3, 4}, {8, 35, 2, 6}, {8, 36, 4, 5}, {8, 37, 6, 6}, {8, 39, -2, 6}, {8, 44, -6, -6}, {8, 45, -1, 4},
	    {8, 52, 1, 6}, {8, 56, -2, 4}, {8, 57, 1, -6}, {8, 58, -7, -6}, {8, 59, -2, -6}, {8, 65, 2, 4}, {8, 70, -1, 6},
	    {8, 71, 3, 4}, {8, 72, -1, -6}, {8, 73, -1, -4}, {8, 76, 5, 6}, {8, 77, 0, 4}, {8, 96, 3, 7}, {8, 104, 7, -2},
	    {8, 105, -4, 2}, {8, 106, -7, 3}, {8, 108, 0, -4}, {8, 114, 3, -6}, {8, 120, -6, 3}, {8, 121, -3, 6},
	    {8, 122, -2, -4}, {8, 124, 0, 6}, {8, 125, -3, -4}, {8, 126, 0, -6}, {8, 128, 4, -2}, {8, 129, -3, -6},
	    {8, 133, 4, -3}, {8, 134, 2, -5}, {8, 136, -4, 3}, {8, 137, -2, 5}, {8, 144, -5, -5}, {8, 145, -7, 2},
	    {8, 146, -4, -4}, {8, 147, 7, -3}, {8, 150, 4, 4}, {8, 154, 2, 5}, {8, 155, 3, -5}, {8, 158, -1, 5},
	    {8, 160, 0, 5}, {8, 161, 1, -5}, {8, 166, 7, 6}, {8, 167, -1, -5}, {8, 168, -3, 5}, {8, 169, 6, -3},
	    {8, 170, 3, 6}, {8, 187, -2, -5}, {8, 193, 5, 5}, {8, 196, -7, -2}, {8, 197, -7, 1}, {8, 198, 0, -5},
	    {8, 199, 1, 5}, {8, 205, -5, -4}, {8, 216, -3, -5}, {8, 217, -6, 2}, {8, 221, 3, 5}, {8, 236, -7, -5},
	    {8, 238, 7, 5}, {8, 239, 5, -2}, {8, 251, 7, -1}, {8, 254, 6, 5}, {8, 255, 6, -2}, {9, 68, -4, 7},
	    {9, 69, 4, -7}, {9, 76, -6, 7}, {9, 77, 7, -5}, {9, 106, -6, 6}, {9, 107, 4, -5}, {9, 128, -1, 7},
	    {9, 129, 6, -7}, {9, 194, 6, -6}, {9, 195, -7, 6}, {9, 214, 5, -4}, {9, 215, 4, 7}, {9, 218, 5, -7},
	    {9, 219, 7, -4}, {9, 230, 4, -6}, {9, 231, -5, 4}, {9, 236, -7, 7}, {9, 237, -6, 5}, {9, 238, 7, -6},
	    {9, 239, 5, -6}, {9, 246, -4, 6}, {9, 247, 1, 7}, {9, 254, -7, -7}, {9, 255, -4, 4}, {9, 264, 1, -7},
	    {9, 265, -4, 5}, {9, 270, 6, -4}, {9, 271, 4, -4}, {9, 302, -7, 5}, {9, 303, -5, -7}, {9, 318, -4, -7},
	    {9, 319, -1, -7}, {9, 342, 7, 7}, {9, 343, -4, -6}, {9, 372, -2, -7}, {9, 373, -5, 5}, {9, 376, -2, 7},
	    {9, 377, 0, 7}, {9, 378, 2, 7}, {9, 379, -6, -7}, {9, 384, 6, 7}, {9, 385, -5, 6}, {9, 408, -3, 7},
	    {9, 409, -4, -5}, {9, 440, 3, -7}, {9, 441, 5, 7}, {9, 468, 3, -4}, {9, 469, 2, -4}, {9, 470, -5, 7},
	    {9, 471, 4, 6}, {9, 474, 6, -5}, {9, 475, 0, -7}, {9, 496, -6, 4}, {9, 497, -3, -7}, {9, 498, 5, -5},
	    {9, 499, 1, 4}, {9, 500, 2, -7}, {10, 1002, 7, -7}, {10, 1003, -7, 4}, {4, 0, 10, 0}, {5, 2, 7, 0},
	    {5, 3, -7, 0}, {5, 4, 5, 0}, {5, 5, 6, 0}, {5, 6, -6, 0}, {5, 7, -5, 0}, {5, 8, -3, 0}, {5, 9, 3, 0},
	    {5, 10, 4, 0}, {5, 11, -4, 0}, {5, 12, 2, 0}, {5, 13, -2, 0}, {5, 14, 15, 0}, {5, 15, 1, 0}, {5, 16, -1, 0},
	    {5, 17, -15, 0}, {5, 18, 14, 0}, {5, 19, 0, 0}, {5, 20, -14, 0}, {5, 21, 13, 0}, {5, 22, -13, 0},
	    {5, 23, 12, 0}, {5, 24, -12, 0}, {5, 25, -8, 0}, {5, 26, -9, 0}, {5, 27, 11, 0}, {5, 28, -11, 0}, {5, 29, 8, 0},
	    {5, 30, 9, 0}, {5, 31, -10, 0}, {5, 0, -20, 0}, {5, 2, 16, 0}, {5, 7, -18, 0}, {5, 8, 18, 0}, {5, 9, -16, 0},
	    {5, 11, 17, 0}, {5, 12, 19, 0}, {5, 13, -19, 0}, {5, 16, -17, 0}, {6, 2, 6, 0}, {6, 3, -31, 0}, {6, 6, -30, 0},
	    {6, 7, -7, 0}, {6, 8, 31, 0}, {6, 9, 30, 0}, {6, 10, 7, 0}, {6, 11, -6, 0}, {6, 12, 5, 0}, {6, 13, -5, 0},
	    {6, 20, 4, 0}, {6, 21, 29, 0}, {6, 28, 3, 0}, {6, 29, 28, 0}, {6, 30, -4, 0}, {6, 31, -28, 0}, {6, 34, -29, 0},
	    {6, 35, -3, 0}, {6, 36, 26, 0}, {6, 37, -26, 0}, {6, 38, -2, 0}, {6, 39, 2, 0}, {6, 40, -27, 0}, {6, 41, -1, 0},
	    {6, 42, 27, 0}, {6, 43, 25, 0}, {6, 44, 1, 0}, {6, 45, -24, 0}, {6, 46, 0, 0}, {6, 47, -25, 0}, {6, 48, 24, 0},
	    {6, 49, 23, 0}, {6, 50, -23, 0}, {6, 52, 22, 0}, {6, 54, -22, 0}, {6, 55, 21, 0}, {6, 58, -21, 0},
	    {6, 61, 20, 0}, {7, 102, 14, 0}, {7, 103, 15, 0}, {7, 106, 9, 0}, {7, 107, -15, 0}, {7, 112, 13, 0},
	    {7, 113, -9, 0}, {7, 114, -14, 0}, {7, 115, 10, 0}, {7, 118, 11, 0}, {7, 119, -13, 0}, {7, 120, 12, 0},
	    {7, 121, 8, 0}, {7, 124, -10, 0}, {7, 125, -12, 0}, {7, 126, -11, 0}, {7, 127, -8, 0}, {6, 0, -39, 0},
	    {6, 1, 39, 0}, {6, 16, -38, 0}, {6, 22, -37, 0}, {6, 24, -36, 0}, {6, 25, 38, 0}, {6, 26, 36, 0},
	    {6, 27, 32, 0}, {6, 29, -32, 0}, {6, 32, -35, 0}, {6, 33, 37, 0}, {6, 38, -34, 0}, {6, 41, 35, 0},
	    {6, 43, 34, 0}, {6, 45, -33, 0}, {6, 47, 33, 0}, {7, 4, -16, 0}, {7, 5, 17, 0}, {7, 6, 18, 0}, {7, 7, 61, 0},
	    {7, 8, -18, 0}, {7, 9, -62, 0}, {7, 10, -61, 0}, {7, 11, -17, 0}, {7, 12, 62, 0}, {7, 13, -15, 0},
	    {7, 14, 59, 0}, {7, 15, 9, 0}, {7, 16, 8, 0}, {7, 17, -8, 0}, {7, 18, -60, 0}, {7, 19, -10, 0}, {7, 20, 57, 0},
	    {7, 21, 14, 0}, {7, 22, 12, 0}, {7, 23, -59, 0}, {7, 24, 7, 0}, {7, 25, 10, 0}, {7, 26, -14, 0},
	    {7, 27, -11, 0}, {7, 28, 11, 0}, {7, 29, -13, 0}, {7, 30, 13, 0}, {7, 31, 60, 0}, {7, 34, -57, 0},
	    {7, 35, 4, 0}, {7, 36, 58, 0}, {7, 37, -12, 0}, {7, 38, 6, 0}, {7, 39, -7, 0}, {7, 40, -6, 0}, {7, 41, -53, 0},
	    {7, 42, -4, 0}, {7, 43, -9, 0}, {7, 46, -56, 0}, {7, 47, -58, 0}, {7, 56, 56, 0}, {7, 57, -55, 0},
	    {7, 60, 55, 0}, {7, 61, -5, 0}, {7, 62, 3, 0}, {7, 63, -54, 0}, {7, 68, -52, 0}, {7, 69, 5, 0}, {7, 70, -3, 0},
	    {7, 71, 52, 0}, {7, 72, 2, 0}, {7, 73, 54, 0}, {7, 74, -1, 0}, {7, 75, -2, 0}, {7, 78, -51, 0}, {7, 79, 1, 0},
	    {7, 80, 50, 0}, {7, 81, -50, 0}, {7, 85, 0, 0}, {7, 88, 53, 0}, {7, 89, -49, 0}, {7, 92, 49, 0}, {7, 93, 51, 0},
	    {7, 96, 48, 0}, {7, 97, -48, 0}, {7, 99, -47, 0}, {7, 104, -46, 0}, {7, 107, 47, 0}, {7, 110, 44, 0},
	    {7, 112, 45, 0}, {7, 113, -42, 0}, {7, 115, -45, 0}, {7, 116, 46, 0}, {7, 117, -44, 0}, {7, 118, -43, 0},
	    {7, 119, 42, 0}, {7, 121, -41, 0}, {7, 122, 41, 0}, {7, 123, -40, 0}, {7, 124, 43, 0}, {7, 125, 40, 0},
	    {8, 168, -31, 0}, {8, 169, -25, 0}, {8, 196, 28, 0}, {8, 197, -22, 0}, {8, 200, -27, 0}, {8, 201, 24, 0},
	    {8, 202, 21, 0}, {8, 203, -29, 0}, {8, 204, -26, 0}, {8, 205, 30, 0}, {8, 206, 31, 0}, {8, 207, 22, 0},
	    {8, 210, -28, 0}, {8, 211, 25, 0}, {8, 212, 26, 0}, {8, 213, 27, 0}, {8, 216, 20, 0}, {8, 217, -24, 0},
	    {8, 218, -21, 0}, {8, 219, -30, 0}, {8, 222, 23, 0}, {8, 223, -23, 0}, {8, 228, 29, 0}, {8, 229, -19, 0},
	    {8, 240, -20, 0}, {8, 241, 19, 0}, {8, 252, 15, 0}, {8, 253, 63, 0}, {8, 254, 16, 0}, {8, 255, -63, 0}
	}};
	// clang-format on
};

} // namespace Libs::Audio::Ajm
