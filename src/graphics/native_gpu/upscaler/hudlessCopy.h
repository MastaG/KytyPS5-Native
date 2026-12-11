// A display buffer a title composites its own scene into (taa.hudless "rgba8_composite"): whether the translator can
// read that colour target through a texture descriptor, and the descriptor itself. Header-only and free of Kyty
// dependencies, so the decision is tested on its own (tests/NativeGpuHudlessDisplayTests.cpp).
//
// The title stretches its render-size scene into an 8_8_8_8 video-out surface (its own tone mapping and dithering,
// display-referred: the pixels are already what the screen shows) and blends its UI on afterwards. A copy of that
// target after the composite, before the UI, is the frame FSR 3 interpolates: same size, orientation and encoding as
// the real frame, so it sees only the UI as the difference between them.
#pragma once
#include <cstddef>
#include <cstdint>

namespace NativeUpscaler::HudlessDisplay {

// CB_COLOR0_INFO.FORMAT (Prospero::ChannelLayout::k8_8_8_8).
inline constexpr uint32_t kChannelLayout8888 = 10;
// CB_COLOR0_INFO.COMP_SWAP (Prospero::ChannelOrder::kStandard): bytes R,G,B,A, as the presenter's R8G8B8A8 frame.
inline constexpr uint32_t kChannelOrderStandard = 0;
// The descriptor's data format (Prospero::BufferFormat::k8_8_8_8UNorm).
inline constexpr uint32_t kBufferFormat8888Unorm = 56;
// CB_COLOR0_INFO.FORMAT 2_10_10_10 (an HDR10 display: A2B10G10R10 with the standard order, R in bits 0-9, PQ-encoded
// by the title), and the descriptor's data format for it (2_10_10_10 UNORM, as Astro's replay copy reads its display).
inline constexpr uint32_t kChannelLayout2101010    = 9;
inline constexpr uint32_t kBufferFormat2101010Unorm = 50;

// The composite's colour target as the CB registers describe it.
struct DisplayTarget {
	uint64_t base = 0; // 40-bit address (CB_COLOR0_BASE and its extension)
	uint32_t width = 0, height = 0;
	uint32_t tile = 0;      // CB_COLOR0_ATTRIB3.COLOR_SW_MODE (the surface's tile mode)
	uint32_t format = 0;    // CB_COLOR0_INFO.FORMAT
	uint32_t order = 0;     // CB_COLOR0_INFO.COMP_SWAP
	uint32_t samples = 1;   // CB_COLOR0_ATTRIB.NUM_SAMPLES + 1
	bool     dcc = false;   // CB_COLOR0_INFO.DCC_ENABLE
	bool     view = false;  // CB_COLOR0_VIEW: a view onto another base or mip
};

// A 2_10_10_10 display (HDR10): copied as its 10-bit values, already PQ-encoded by the title.
inline bool IsTenBit(const DisplayTarget& t) {
	return t.format == kChannelLayout2101010;
}

// Why this target cannot be copied as it is, else nullptr. `cap_w`/`cap_h` are the HUD-less slot's extent.
// `ten_bit`: the profile lists HDR composites (taa.hudless.hdr_composite_shader_hashes), so a 2_10_10_10 display is
// copyable too; without them only 8_8_8_8 is.
inline const char* Refuse(const DisplayTarget& t, uint32_t cap_w, uint32_t cap_h, bool ten_bit = false) {
	if (t.base == 0) return "no display target";
	if (t.width == 0 || t.height == 0) return "display has no extent";
	if (IsTenBit(t) && !ten_bit) return "display is 2_10_10_10 and the profile lists no HDR composite";
	if (t.format != kChannelLayout8888 && !IsTenBit(t)) return "display is not 8_8_8_8";
	if (t.order != kChannelOrderStandard) return "display is not in the standard channel order";
	if (t.samples != 1) return "display is multisampled";
	if (t.dcc) return "display has DCC";
	if (t.view) return "display is a view onto another base";
	if (t.tile == 0 || t.tile > 31) return "display is linear (no tile mode a descriptor reads)";
	if (t.width > cap_w || t.height > cap_h) return "display is larger than the HUD-less slot";
	return nullptr;
}

// Whether a pixel shader's code hash is one of the title's scene composites into the display: the profile's main one
// (taa.hudless.composite_shader_hash) or one of its further ones (composite_shader_hashes, other output modes).
inline bool IsComposite(uint64_t hash, uint64_t main, const uint64_t* more, size_t more_count) {
	if (hash == 0 || main == 0) return false;
	if (hash == main) return true;
	for (size_t i = 0; i < more_count; i++) {
		if (more[i] == hash) return true;
	}
	return false;
}

// A profile's shader hash string: 1..16 hex digits, "0x" allowed in front, nothing after, so a mistyped entry is
// dropped instead of being read as some other hash. False for anything else, or for 0.
inline bool ParseHash(const char* s, uint64_t* out) {
	if (s == nullptr) return false;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
	uint64_t v = 0;
	unsigned n = 0;
	for (; s[n] != '\0'; n++) {
		const char c = s[n];
		const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (d < 0 || n >= 16) return false;
		v = (v << 4u) | static_cast<uint64_t>(d);
	}
	if (n == 0 || v == 0) return false;
	*out = v;
	return true;
}

// The descriptor the copy's image_load reads the display through: the surface as the video-out buffer registers it
// (8_8_8_8 or 2_10_10_10 UNORM, standard channels), so the texture unit undoes the tiling and the copy is exact.
inline void Descriptor(const DisplayTarget& t, uint32_t out[8]) {
	const uint32_t format = IsTenBit(t) ? kBufferFormat2101010Unorm : kBufferFormat8888Unorm;
	out[0] = static_cast<uint32_t>(t.base >> 8u);
	out[1] = static_cast<uint32_t>(t.base >> 40u) | (format << 20u) | (((t.width - 1u) & 3u) << 30u);
	out[2] = ((t.width - 1u) >> 2u) | ((t.height - 1u) << 14u);
	// DST_SEL X,Y,Z,W = R,G,B,A (SQ_SEL_X/Y/Z/W = 4,5,6,7); TYPE 9 (a 2-D image); the display's tile mode.
	out[3] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (t.tile << 20u) | (9u << 28u);
	out[4] = out[5] = out[6] = out[7] = 0;
}

} // namespace NativeUpscaler::HudlessDisplay
