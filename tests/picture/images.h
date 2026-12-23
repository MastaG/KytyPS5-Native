// Image descriptors for tests: 2D, one level, X Y Z W in order, every other field zero.
#pragma once
#include "graphics/picture/gpu/image.h"

namespace PictureTests {
inline constexpr uint32_t kR8 = 1, kR32f = 22, kRg16f = 29, kRgba16f = 71;

inline Picture::Gpu::Texture Image(uint32_t w, uint32_t h, uint32_t format, uint64_t address) {
	Picture::Gpu::Texture t {};
	t.fields[0] = static_cast<uint32_t>(address >> 8u);
	t.fields[1] = static_cast<uint32_t>(address >> 40u) | (((w - 1u) & 3u) << 30u) | (format << 20u);
	t.fields[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	t.fields[3] = (9u << 28u) | (27u << 20u) | 0xfacu;
	return t;
}
} // namespace PictureTests
