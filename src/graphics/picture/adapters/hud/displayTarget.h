// A display buffer as the game's last pass writes it: whether a compute program can read it through a T#, and that T#.
//
// The copy is compared with the frame the presenter shows. Another channel order, format or size would differ everywhere: all of it would be
// taken for HUD, and the generated frame replaced by the real one.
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

inline bool IsTenBit(const DisplayTarget& t) {
	return t.format == kChannelLayout2101010;
}

// Why the copy cannot take this target; null: it can. `room`: the largest picture. `ten_bit`: 2_10_10_10 too, for a title whose HDR passes are
// known; its pixels are copied as they are, encoded for the display by the game.
inline const char* Refuse(const DisplayTarget& t, Size room, bool ten_bit) {
	if (t.base == 0) return "no display target";
	if (t.width == 0 || t.height == 0) return "display has no extent";
	if (IsTenBit(t) && !ten_bit) return "display is 2_10_10_10 and the profile lists no HDR composite";
	if (t.format != kChannelLayout8888 && !IsTenBit(t)) return "display is not 8_8_8_8";
	if (t.order != kChannelOrderStandard) return "display is not in the standard channel order";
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
