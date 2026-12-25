// Shaders by number, with a hash of the test's choice, and the log lines of a test.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace PictureTests {

inline std::map<uint64_t, uint64_t>& ShaderHashes() {
	static std::map<uint64_t, uint64_t> hashes;
	return hashes;
}
inline uint64_t UnreadableShader(unsigned n) { // (nothing is mapped there)
	Picture::Gpu::SetGuestBacking({.patched_hash = [](uint64_t code, uint64_t* hash) {
		const auto it = ShaderHashes().find(code);
		if (it == ShaderHashes().end()) return false;
		*hash = it->second;
		return true;
	}});
	const uint64_t at = 0x700000000000ull + n * 0x100u;
	ShaderHashes().erase(at);
	return at;
}
inline uint64_t FakeShader(unsigned n, uint64_t hash = 0x1234) { // hash 0: a copy of one that could not be read
	const uint64_t at  = UnreadableShader(n);
	ShaderHashes()[at] = hash;
	return at;
}

class LogLines {
public:
	LogLines() {
		Lines().clear();
		Picture::LogSetSink([](const char* line) { Lines().emplace_back(line); });
	}
	~LogLines() { Picture::LogSetSink(nullptr); }
	LogLines(const LogLines&)            = delete;
	LogLines& operator=(const LogLines&) = delete;
	static void          Clear() { Lines().clear(); }
	[[nodiscard]] size_t Count() const { return Lines().size(); }
	[[nodiscard]] bool   Has(size_t line, const char* part) const { return line < Count() && Lines()[line].find(part) != std::string::npos; }
	[[nodiscard]] bool   Any(const char* part) const {
        for (size_t i = 0; i < Count(); i++) {
            if (Has(i, part)) return true;
        }
        return false;
	}

private:
	static std::vector<std::string>& Lines() {
		static std::vector<std::string> lines;
		return lines;
	}
};

} // namespace PictureTests
