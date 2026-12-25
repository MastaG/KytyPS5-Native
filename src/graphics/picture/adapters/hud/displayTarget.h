// A display buffer as the game's last pass writes it: whether a compute program can read it through a T#, and that T#.
//
// The copy is compared with the frame the presenter shows. Another channel order, format or size would differ everywhere: all of it would be
// taken for HUD, and the generated frame replaced by the real one. For frame generation the presenter turns a 2_10_10_10 display of either
// order into one with red in the lowest bits, as the copy has it; an 8_8_8_8 one with blue there stays as it is, and is refused.
#pragma once
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Adapters::Hud {

// CB_COLOR0_INFO.FORMAT: the two layouts a display has.
inline constexpr uint32_t kChannelLayout8888    = 10;
inline constexpr uint32_t kChannelLayout2101010 = 9;
// CB_COLOR0_INFO.COMP_SWAP: red in the lowest bits, or blue.
inline constexpr uint32_t kChannelOrderStandard  = 0;
inline constexpr uint32_t kChannelOrderAlternate = 1;

struct DisplayTarget { // from the colour target's registers
	uint64_t base = 0;
	uint32_t width = 0, height = 0;
	uint32_t tile    = 0; // the tile mode
	uint32_t format  = 0; // kChannelLayout...
	uint32_t order   = 0; // kChannelOrder...
	uint32_t samples = 1;
	bool     dcc     = false; // compressed
	bool     view    = false; // a view onto another base or level
};
// The first colour target of a draw. `reg`: a context register's value by its offset in dwords.
template <class Registers>
DisplayTarget DisplayTargetOf(Registers&& reg) {
	const uint32_t info = reg(0x31cu), size = reg(0x3b0u); // CB_COLOR0_INFO, _ATTRIB2; below also _BASE, _BASE_EXT, _ATTRIB3, _ATTRIB, _VIEW
	return {.base    = static_cast<uint64_t>(reg(0x318u)) << 8u | static_cast<uint64_t>(reg(0x390u) & 0xffu) << 40u,
	        .width   = (size >> 14u & 0x3fffu) + 1u,
	        .height  = (size & 0x3fffu) + 1u,
	        .tile    = reg(0x3b8u) >> 14u & 31u,
	        .format  = info >> 2u & 0x1fu,
	        .order   = info >> 11u & 3u,
	        .samples = (reg(0x31du) >> 12u & 7u) + 1u,
	        .dcc     = (info >> 28u & 1u) != 0,
	        .view    = reg(0x31bu) != 0};
}

inline bool IsTenBit(const DisplayTarget& t) {
	return t.format == kChannelLayout2101010;
}

// Why the copy cannot take this target; null: it can. `room`: the largest picture. `ten_bit`: 2_10_10_10 too, for a title that is known to have
// such a display; its pixels are copied as they are, encoded for the display by the game.
inline const char* Refuse(const DisplayTarget& t, Size room, bool ten_bit) {
	if (t.base == 0) return "no display target";
	if (t.width == 0 || t.height == 0) return "display has no extent";
	if (IsTenBit(t) && !ten_bit) return "display is 2_10_10_10 and the profile lists no HDR composite";
	if (t.format != kChannelLayout8888 && !IsTenBit(t)) return "display is not 8_8_8_8";
	if (t.order != kChannelOrderStandard && !(IsTenBit(t) && t.order == kChannelOrderAlternate)) return "display is not in a channel order that is read";
	if (t.samples != 1) return "display is multisampled";
	if (t.dcc) return "display has DCC";
	if (t.view) return "display is a view onto another base";
	if (t.tile == 0 || t.tile > 31) return "display is linear (no tile mode a descriptor reads)";
	if (t.width > room.w || t.height > room.h) return "display is larger than the HUD-less slot";
	return nullptr;
}

// Reads red as red in either order.
inline Gpu::Texture TextureOf(const DisplayTarget& t) {
	constexpr uint32_t k8888Unorm = 56, k2101010Unorm = 50; // the T#'s formats
	constexpr uint32_t kSelectZyxw = 6u | (5u << 3u) | (4u << 6u) | (7u << 9u);
	Gpu::Texture       out = Gpu::LinearTexture(t.base, t.width, t.height, IsTenBit(t) ? k2101010Unorm : k8888Unorm);
	if (t.order == kChannelOrderAlternate) out.fields[3] = (out.fields[3] & ~0xfffu) | kSelectZyxw;
	out.fields[3] |= t.tile << 20u;
	return out;
}

} // namespace Picture::Adapters::Hud
