#include "graphics/picture/framegen/xefg/sha256.h"

#include <array>
#include <bit>
#include <cstring>

namespace Picture::FrameGen::Xefg {
namespace {

constexpr std::array<uint32_t, 64> kRounds {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
    0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
    0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
    0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

using State = std::array<uint32_t, 8>;

void Block(State& state, const uint8_t* p) {
	std::array<uint32_t, 64> w;
	for (size_t i = 0; i < 16; i++) {
		uint32_t v = 0;
		std::memcpy(&v, p + i * 4, 4);
		w[i] = __builtin_bswap32(v);
	}
	for (size_t i = 16; i < 64; i++) {
		const uint32_t a = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
		const uint32_t b = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i]             = w[i - 16] + a + w[i - 7] + b;
	}
	State s = state;
	for (size_t i = 0; i < 64; i++) {
		const uint32_t t1 = s[7] + (std::rotr(s[4], 6) ^ std::rotr(s[4], 11) ^ std::rotr(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + kRounds[i] + w[i];
		const uint32_t t2 = (std::rotr(s[0], 2) ^ std::rotr(s[0], 13) ^ std::rotr(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
		s                 = {t1 + t2, s[0], s[1], s[2], s[3] + t1, s[4], s[5], s[6]};
	}
	for (size_t i = 0; i < 8; i++) state[i] += s[i];
}

} // namespace

std::string Sha256(std::span<const uint8_t> bytes) {
	State  state {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	size_t at = 0;
	for (; at + 64 <= bytes.size(); at += 64) Block(state, bytes.data() + at);
	std::array<uint8_t, 128> tail {};
	const size_t             left = bytes.size() - at, end = left < 56 ? 64 : 128;
	if (left != 0) std::memcpy(tail.data(), bytes.data() + at, left);
	tail[left]          = 0x80;
	const uint64_t bits = __builtin_bswap64(static_cast<uint64_t>(bytes.size()) * 8);
	std::memcpy(tail.data() + end - 8, &bits, 8);
	for (size_t i = 0; i < end; i += 64) Block(state, tail.data() + i);
	std::string out;
	for (uint32_t v: state) {
		for (int shift = 28; shift >= 0; shift -= 4) out += "0123456789abcdef"[(v >> shift) & 15u];
	}
	return out;
}

} // namespace Picture::FrameGen::Xefg
