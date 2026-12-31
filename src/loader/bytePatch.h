#pragma once

// A change of a title's code that a file of the title's names (beta/title-profiles): the bytes that stand at a place, and those that take theirs.
// Every address there is of one executable, so nothing is written before the bytes at each place have been compared with the file's and the entry's.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Loader {
class CodeRoom;

struct BytePatch {
	static constexpr size_t kMost = 8;

	uint32_t rva = 0; // from the executable's start
	uint8_t  len = 0;
	uint8_t  from[kMost] {}, to[kMost] {};
};

// 1 to `most` bytes as hex digits, small letters. Empty: `text` is not that.
inline std::vector<uint8_t> HexBytes(const std::string& text, size_t most) {
	if (text.size() % 2 != 0 || text.size() > 2 * most || text.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
	const auto           digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
	std::vector<uint8_t> out(text.size() / 2);
	for (size_t i = 0; i < out.size(); i++) out[i] = static_cast<uint8_t>(digit(text[2 * i]) * 16 + digit(text[2 * i + 1]));
	return out;
}
// The same for a patch, 1 to 8. 0: `text` is not that.
inline uint8_t PatchBytes(const std::string& text, uint8_t (&out)[BytePatch::kMost]) {
	const auto bytes = HexBytes(text, sizeof(out));
	std::copy(bytes.begin(), bytes.end(), out);
	return static_cast<uint8_t>(bytes.size());
}

// `from` at p (the loaded code, or the file's bytes).
inline bool PatchMatches(const uint8_t* p, const BytePatch& patch) {
	return patch.len > 0 && patch.len <= BytePatch::kMost && std::memcmp(p, patch.from, patch.len) == 0;
}

// The code of a loaded executable (loadedCode.h makes it from a program).
struct LoadedCode {
	uint8_t* text  = nullptr;
	uint64_t bytes = 0; // as many as its file has of it
	uint64_t spare = 0; // bytes behind those, in the last page of the code, that nothing of the title's uses
	CodeRoom* room = nullptr; // who has those (codeRoom.h)
	uint64_t image = 0; // from `text` to the end of the executable, with its data
	std::function<void(uint32_t at, uint8_t* to, uint32_t n)> read_file; // what the file has there
	std::function<bool(uint32_t at, uint32_t n)>              flush;     // after a write
	std::vector<BytePatch>* changes = nullptr; // what Kyty has changed there so far: a patch of the player's keeps off it (gamePatch.cpp)

	[[nodiscard]] bool Has(uint32_t at, uint32_t n) const { return text != nullptr && n <= bytes && at <= bytes - n; }
	// The loaded bytes are still the file's: no other patch is on them.
	[[nodiscard]] bool AsInFile(uint32_t at, uint32_t n) const {
		if (!Has(at, n)) return false;
		std::string original(n, '\0');
		read_file(at, reinterpret_cast<uint8_t*>(original.data()), n);
		return std::memcmp(text + at, original.data(), n) == 0;
	}
};

enum class PatchPlace {
	Fits,      // `from`, as in the file
	Written,   // `to` stands there already
	Changed,   // another patch has changed the bytes
	OtherCode, // the executable is another one
};
inline PatchPlace Look(const LoadedCode& code, const BytePatch& patch) {
	if (patch.len == 0 || patch.len > BytePatch::kMost || !code.Has(patch.rva, patch.len)) return PatchPlace::OtherCode;
	const bool as_in_file = code.AsInFile(patch.rva, patch.len);
	if (PatchMatches(code.text + patch.rva, patch)) return as_in_file ? PatchPlace::Fits : PatchPlace::Changed;
	if (std::memcmp(code.text + patch.rva, patch.to, patch.len) == 0) return PatchPlace::Written;
	return as_in_file ? PatchPlace::OtherCode : PatchPlace::Changed;
}
// False: the instruction cache could not be flushed, and the title must not run.
inline bool Write(const LoadedCode& code, const BytePatch& patch) {
	std::memcpy(code.text + patch.rva, patch.to, patch.len);
	if (code.changes != nullptr) code.changes->push_back(patch);
	return code.flush(patch.rva, patch.len);
}

} // namespace Loader
