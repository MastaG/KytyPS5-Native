// Which images Kyty's compute programs take (T#, the GPU's image descriptor), and the linear planes they write (V#, its buffer descriptor).
#pragma once
#include <array>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/shader/shaderBindings.h"

namespace Picture::Gpu {
using Texture = Libs::Graphics::ShaderTextureResource;

// An image without tiling in a buffer: rows of `pitch` elements of `bpp` bytes, each a multiple of 256 bytes long.
struct LinearPlane {
	uint64_t offset = 0, bytes = 0;
	uint32_t w = 0, h = 0, bpp = 0, pitch = 0, format = 0;
};

inline uint32_t FormatOf(const Texture& t) { // by its number, as in the T# and the V#
	return static_cast<uint32_t>(t.Format());
}
inline Size SizeOf(const Texture& t) {
	return {t.Width5() + 1u, t.Height5() + 1u};
}
inline constexpr uint32_t kR32ui = 20, kR32f = 22, kRg16f = 29, kRgba16f = 71; // the formats that rules ask for by name

// The formats the programs copy, by the T#'s number. Short on purpose: each further one needs its own check on the board.
inline uint32_t BytesPerElement(uint32_t format) {
	switch (format) {
		case 1: return 1;  // 8_UNORM
		case 13: return 2; // 16_FLOAT
		case 22: return 4; // 32_FLOAT
		case 29: return 4; // 16_16_FLOAT
		case 36: return 4; // 11_11_10_FLOAT
		case 50: return 4; // 2_10_10_10_UNORM
		case 71: return 8; // 16_16_16_16_FLOAT
		default: return 0; // not taken
	}
}
// One of those with the three colours: what a program of Kyty's can scale, for the hardware converts what it samples and stores.
inline bool HasColours(uint32_t format) {
	return format == kRgba16f || format == 36 || format == 50;
}
// A 2D colour view of the whole first level, whatever its format: enough for a program that reads it through the game's own T#, where
// the hardware converts.
inline bool Plain2DShape(const Texture& t) {
	return t.Type() == Libs::Graphics::Prospero::ImageType::kColor2D && t.BaseLevel() == 0 && t.Depth() == 0 && t.BaseArray5() == 0 &&
	       t.Width5() + 1u >= 32 && t.Height5() + 1u >= 18;
}
inline bool Plain2D(const Texture& t) {
	return Plain2DShape(t) && BytesPerElement(FormatOf(t)) != 0;
}

inline constexpr uint32_t kSelectXyzw = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u); // DST_SEL: every channel as it is stored

// The V# of `p` when it begins at `base` (p.offset is not added): one record an element.
inline std::array<uint32_t, 4> BufferWords(uint64_t base, const LinearPlane& p) {
	return {static_cast<uint32_t>(base), (static_cast<uint32_t>(base >> 32u) & 0xffffu) | ((p.bpp & 0x3fffu) << 16u), p.pitch * p.h,
	        kSelectXyzw | ((p.format & 0x7fu) << 12u) | (1u << 24u)}; // (1 << 24: RESOURCE_LEVEL, always set on this GPU)
}
// The T# of a linear image at `va`, a multiple of 256.
inline Texture LinearTexture(uint64_t va, uint32_t w, uint32_t h, uint32_t format) {
	Texture t {};
	t.fields[0] = static_cast<uint32_t>(va >> 8u);
	t.fields[1] = static_cast<uint32_t>(va >> 40u) | (format << 20u) | (((w - 1u) & 3u) << 30u);
	t.fields[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	t.fields[3] = kSelectXyzw | (static_cast<uint32_t>(Libs::Graphics::Prospero::ImageType::kColor2D) << 28u);
	return t;
}

} // namespace Picture::Gpu
