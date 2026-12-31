#pragma once

// SHA-256 (FIPS 180-4) of a few bytes at once: to compare code with what a file says of it, without the code itself in that file.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Common {

using Sha256Sum = std::array<uint8_t, 32>;

inline Sha256Sum Sha256(std::span<const uint8_t> bytes) {
	static constexpr uint32_t k[64] = {
	    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
	    0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
	    0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
	    0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
	    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t             h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	std::vector<uint8_t> all(bytes.begin(), bytes.end()); // with a one bit, zeros, and the length in bits
	all.push_back(0x80);
	while (all.size() % 64 != 56) all.push_back(0);
	for (int shift = 56; shift >= 0; shift -= 8) all.push_back(static_cast<uint8_t>((uint64_t {bytes.size()} * 8) >> shift));
	for (size_t block = 0; block < all.size(); block += 64) {
		uint32_t w[64];
		for (size_t i = 0; i < 16; i++) {
			const uint8_t* at = &all[block + 4 * i];
			w[i]              = uint32_t {at[0]} << 24u | uint32_t {at[1]} << 16u | uint32_t {at[2]} << 8u | at[3];
		}
		for (size_t i = 16; i < 64; i++) {
			const uint32_t a = w[i - 15], b = w[i - 2];
			w[i] = w[i - 16] + (std::rotr(a, 7) ^ std::rotr(a, 18) ^ (a >> 3u)) + w[i - 7] + (std::rotr(b, 17) ^ std::rotr(b, 19) ^ (b >> 10u));
		}
		uint32_t s[8];
		for (size_t i = 0; i < 8; i++) s[i] = h[i];
		for (size_t i = 0; i < 64; i++) {
			const uint32_t one = s[7] + (std::rotr(s[4], 6) ^ std::rotr(s[4], 11) ^ std::rotr(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
			const uint32_t two = (std::rotr(s[0], 2) ^ std::rotr(s[0], 13) ^ std::rotr(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
			for (size_t j = 7; j > 0; j--) s[j] = s[j - 1];
			s[4] += one;
			s[0] = one + two;
		}
		for (size_t i = 0; i < 8; i++) h[i] += s[i];
	}
	Sha256Sum sum {};
	for (size_t i = 0; i < 32; i++) sum[i] = static_cast<uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
	return sum;
}

} // namespace Common
