// Which of the game's passes the translator has to look at.
//
// A command buffer that runs as the game wrote it is only scanned, and the scanner takes out the few packets that a part of Kyty acts on: a
// TAA, a last pass, the draw of a UI. This says which. One too many costs time at every pass with that shader; one missing, and the part
// that waits for it never sees its frame.
#pragma once
#include <cstdint>
#include <utility>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters {

enum class Cut : uint8_t { // how often a shader's passes are taken out
	No,
	Every,
	OnceA,    // the first one of a frame
	OnceB,    // the same, counted apart from OnceA
	OnceEach, // the first one of a frame, and the first one into each display buffer
};

// The shaders that a title's profile names, with what each is for. A shader named twice counts as what stands first.
class PassRoles {
public:
	// `tone_curve`: Kyty gives the pass with the tone table another curve. (Without that it is nobody's.)
	explicit PassRoles(const Facts::TitleProfile& profile, bool tone_curve = false);
	struct Role {
		uint64_t    hash = 0;
		Cut         cut  = Cut::No;
		const char* name = ""; // the profile's entry, for the log
	};
	[[nodiscard]] Role Of(uint64_t hash) const;
	[[nodiscard]] bool Empty() const { return roles_.empty(); }

private:
	void Add(uint64_t hash, Cut cut, const char* name);
	void Add(const std::vector<uint64_t>& hashes, Cut cut, const char* name);

	std::vector<Role> roles_;
};

// The same by the shader's address. Any thread: this is asked for every draw and dispatch that is scanned.
class PassFilter {
public:
	explicit PassFilter(PassRoles roles): roles_(std::move(roles)) {}
	Cut Of(uint64_t shader); // No as well while the shader cannot be read

private:
	void Log(uint64_t shader, const PassRoles::Role& role);

	const PassRoles         roles_;
	Gpu::ShaderClasses<Cut> cuts_ {4096};
	FirstFew                tell_ {32};
};

// The depth image that a draw writes, from its context registers (from 0x28000 on, by dword).
struct DepthWrite {
	uint64_t base = 0; // 0: it writes none
	uint32_t w = 0, h = 0, z_info = 0;
};
DepthWrite DepthWriteOf(const uint32_t* context);

} // namespace Picture::Adapters
