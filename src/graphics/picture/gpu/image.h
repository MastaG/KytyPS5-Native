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
// The DST_SEL of an image of `format`, as the games' own have it: 0 and 1 for the channels that the format does not hold. An image_store goes by it as well: with
// kSelectXyzw a store into a 16_16 image leaves the second channel 0 (measured on the BC-250). The formats with three or four channels keep all four: Kyty's programs
// always write four values, and what a W does in 11_11_10, which holds none, is not measured. Every format of BytesPerElement has its line here on purpose.
inline constexpr uint32_t SelectOf(uint32_t format) {
	constexpr uint32_t kOne = 1u << 9u;
	switch (format) {
		case 1:
		case 13:
		case kR32f: return 4u | kOne;
		case kRg16f: return 4u | (5u << 3u) | kOne;
		case 36:
		case 50:
		case kRgba16f:
		default: return kSelectXyzw;
	}
}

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
	t.fields[3] = SelectOf(format) | (static_cast<uint32_t>(Libs::Graphics::Prospero::ImageType::kColor2D) << 28u);
	return t;
}
// An image of Kyty's own that programs write and sample, in the tiling of render targets: tiles of 64 KiB, as many as cover it, with no compression data.
inline constexpr uint64_t kTileBytes = 0x10000;
// What it takes, at a multiple of kTileBytes. `format`: with 4 or 8 bytes a pixel, else 0.
inline uint64_t TiledBytes(Size size, uint32_t format) {
	const uint32_t bytes = BytesPerElement(format);
	if (bytes != 4 && bytes != 8) return 0;
	const uint64_t w = 128, h = bytes == 4 ? 128 : 64; // of a tile
	return (size.w + w - 1) / w * ((size.h + h - 1) / h) * kTileBytes;
}
inline Texture TiledTexture(uint64_t va, Size size, uint32_t format) {
	Texture t = LinearTexture(va, size.w, size.h, format);
	t.fields[3] |= static_cast<uint32_t>(Libs::Graphics::Prospero::TileMode::kRenderTarget) << 20u;
	return t;
}

} // namespace Picture::Gpu
