// The push constants of a compiled shader, to hold them against the struct that is pushed.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>

namespace PictureTests {

// Where the compiled shader reads each of its push constants: the names and offsets of the struct Pc in its SPIR-V.
inline std::map<std::string, size_t> ShaderOffsets(std::span<const uint32_t> code_words) {
	constexpr uint32_t kOpName = 5, kOpMemberName = 6, kOpMemberDecorate = 72, kOffset = 35, kHeaderWords = 5;
	const auto text = [](const uint32_t* words) { return std::string(reinterpret_cast<const char*>(words)); };

	uint32_t                        pc = 0; // the struct's id; its name comes before those of its members
	std::map<uint32_t, std::string> names;
	std::map<std::string, size_t>   offsets;
	for (size_t i = kHeaderWords; i < code_words.size(); i += code_words[i] >> 16u) {
		const uint32_t* op   = code_words.data() + i;
		const uint32_t  code = op[0] & 0xffffu;
		if (code == kOpName && text(op + 2) == "Pc") pc = op[1];
		if (code == kOpMemberName && op[1] == pc) names[op[2]] = text(op + 3);
		if (code == kOpMemberDecorate && op[1] == pc && op[3] == kOffset) offsets[names[op[2]]] = op[4];
	}
	return offsets;
}

} // namespace PictureTests
