// Shaders that exist by their hash alone: an address and what it hashes to.
#pragma once
#include "graphics/picture/gpu/guestRead.h"

#include <map>

namespace PictureTests {
struct Shaders {
	static std::map<uint64_t, uint64_t>& All() {
		static std::map<uint64_t, uint64_t> all;
		return all;
	}
	static int& Asked() { // how often a shader was hashed
		static int n = 0;
		return n;
	}
	explicit Shaders(std::map<uint64_t, uint64_t> shaders) {
		All()   = std::move(shaders);
		Asked() = 0;
		Picture::Gpu::SetGuestBacking({.patched_hash = [](uint64_t code, uint64_t* hash) {
			const auto it = All().find(code);
			if (it == All().end()) return false;
			Asked()++;
			*hash = it->second;
			return true;
		}});
	}
	~Shaders() { Picture::Gpu::SetGuestBacking({}); }
	Shaders(const Shaders&)            = delete;
	Shaders& operator=(const Shaders&) = delete;
};
} // namespace PictureTests
