// What one shader writes to memory: how many instructions do, and through which descriptors, as places to read them from.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Picture {

// Where a shader has a descriptor from: user data register `ud`, then a pointer load at each offset but the last. depth 0: in the registers.
struct DescriptorPath {
	uint32_t                ud = 0, depth = 0;
	std::array<uint32_t, 2> off {};
	bool                    operator==(const DescriptorPath&) const = default;
};
struct ShaderStores {
	static constexpr size_t kPaths = 16;

	uint64_t                    hash = 0;
	uint32_t                    images = 0, buffers = 0;
	uint32_t                    raw = 0;     // through an address, with no descriptor
	uint32_t                    unknown = 0; // of images and buffers: its code does not show where the descriptor is from, or there were too many
	std::vector<DescriptorPath> through;     // the others' descriptors, each once, those of images first
	[[nodiscard]] bool          Any() const { return images + buffers + raw != 0; }
};

} // namespace Picture
