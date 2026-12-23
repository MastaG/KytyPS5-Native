// The number by which a profile knows a shader: made here from its code, for all who need it (gpu/guestRead.h CodeHash64, the pass capture that
// profiles are written from, the shaders that Kyty patches), and as a profile writes it.
#pragma once
#include <cstddef>
#include <cstdint>

namespace Picture::Facts {

// FNV-1a 64 over the first 64 dwords, a shorter shader's with what lies behind it. There is none of fewer: who cannot read them all has no hash (0).
constexpr size_t kHashedWords = 64;
inline uint64_t  HashOfCode(const uint32_t (&words)[kHashedWords]) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (const uint32_t w: words) h = (h ^ w) * 0x100000001b3ull;
	return h;
}

// 1 to 16 hex digits, "0x" allowed in front. False, and `out` as it was, for anything else and for 0: a mistyped entry is dropped, it does not
// become another shader's hash.
inline bool ParseCodeHash(const char* s, uint64_t* out) {
	if (s == nullptr) return false;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
	uint64_t v = 0;
	unsigned n = 0;
	for (; s[n] != '\0'; n++) {
		const char c = s[n];
		const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (d < 0 || n >= 16) return false;
		v = (v << 4u) | static_cast<uint64_t>(d);
	}
	if (n == 0 || v == 0) return false;
	*out = v;
	return true;
}

} // namespace Picture::Facts
