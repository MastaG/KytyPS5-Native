// One dispatch or draw of a game as the translator shows it to the TAA adapter.
#pragma once
#include <array>
#include <cstdint>
#include <optional>

#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Adapters::Taa {

struct UserData {
	std::array<uint32_t, 32> registers {};
	uint32_t                 have = 0; // a bit for each that is known

	UserData() = default;
	UserData(const uint32_t* from, uint32_t known): have(known) { // (`from` holds at least the known ones)
		for (uint32_t i = 0; i < 32; i++) {
			if ((known >> i & 1u) != 0) registers[i] = from[i];
		}
	}
	bool Read(const Gpu::Path& path, void* to, size_t n, uint64_t* at = nullptr) const { return Gpu::ReadPath(registers.data(), have, path, to, n, at); }
	bool Find(const Gpu::Path& path, uint64_t* at) const { return Gpu::ResolvePath(registers.data(), have, path, at); }
};

struct Pass {
	uint64_t        packet = 0; // where it is in the game's commands
	uint64_t        shader = 0; // the address of its code
	const uint32_t* ud     = nullptr;
	uint32_t        have   = 0;
	bool            compute_ring = false;
};

// A run of the TAA. For one that is a draw: the packet and the shader are those of the pass where the upscaler takes its place, the user data
// the draw's own.
struct Run {
	uint64_t                    packet = 0, shader = 0;
	UserData                    ud {};
	bool                        compute_ring = false;
	uint64_t                    number       = 0; // counts every run, also those that are not taken
	std::optional<Gpu::Texture> result {};        // of a draw: its output, by its reader's descriptor
	Gpu::Texture                history {};       // of a draw: RasterTaa::Draw::history
};

} // namespace Picture::Adapters::Taa
