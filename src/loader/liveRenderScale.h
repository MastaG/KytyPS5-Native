#ifndef KYTY_LOADER_LIVE_RENDER_SCALE_H_
#define KYTY_LOADER_LIVE_RENDER_SCALE_H_

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

// KYTY_LIVE_RENDER_SCALE (runtimeLinker.cpp; "menu" in PPSA38500's title defaults, 0 off; 01.002.001 and 01.003.001): the render scale while the
// game runs, for the Home menu's "Render resolution" rows (loader/renderResolution.h). Inactive unless the variable was
// set at start and the executable's bytes matched.
namespace Loader::LiveRenderScale {

bool                          Active();
float                         StartScale(); // the scale the game started with (KYTY_RENDER_RESOLUTION's, else GameScale)
float                         GameScale();  // the setter's own at start: the game's, or its render preset patch's
float                         Ps5Scale();   // the setter's float as shipped: the PS5's 2560x1440 at the 4K output
float                         MaxScale();   // what the game's render memory plan takes: max(Ps5Scale, GameScale)
float                         Scale();      // the last one asked for
bool                          Busy();       // a reset asked for and not done yet
std::pair<uint32_t, uint32_t> RenderSize(); // the title's render size now ({0, 0} when inactive)
bool                          Changes();    // changes work while the game runs; else a choice waits for the next start
std::pair<uint32_t, uint32_t> SizeAsked();  // the size that changes come to, at an output of 4K: the title's now, or the one a reset is still on its
                                            // way to. {0, 0}: not known, another output, no Changes, or the PSSR path's own. Any thread, any number of times: one load
void                          Request(float scale); // [0.2, 1]; applied through the title's reset (nothing without Changes)
bool                          Pssr();               // on the base-console PSSR path (KYTY_PSSR_LIVE, on): the scale is
                                                    // PssrUnlock's, the PSSR render method's load, 720p..1440p

// The render loop's frame check, where the title looks at its reset flag before it lets the next frame go (runtimeLinker.cpp):
//   test r14b, 1; jne +0x1d; cmp byte [rip + disp32], 0; jne +0x14
// `code` holds its bytes, `at` is their address and `flag` the reset flag's. False: this is not that code, and nothing may be
// written there.
constexpr size_t kFrameCheckBytes = 15, kFrameCheckFlagCmp = 6; // (the compare's place in it)
inline bool      IsFrameCheck(const uint8_t* code, uint64_t at, uint64_t flag) {
	constexpr uint8_t kHead[8] = {0x41, 0xf6, 0xc6, 0x01, 0x75, 0x1d, 0x80, 0x3d};
	constexpr uint8_t kTail[3] = {0x00, 0x75, 0x14};
	int32_t           disp     = 0;
	std::memcpy(&disp, code + 8, 4);
	return std::memcmp(code, kHead, 8) == 0 && std::memcmp(code + 12, kTail, 3) == 0 &&
	       at + kFrameCheckFlagCmp + 7 + static_cast<uint64_t>(static_cast<int64_t>(disp)) == flag;
}

// The title takes output * scale and drops the fraction: a scale a hair under a whole size (0.3333333 for a third: the
// float is 0.33333331) gave 1279x719, a size no upscaler preset has. Such a scale is raised by the few float steps that
// reach the whole size it means, on both axes of both outputs; a scale that means a fraction stays as it is.
inline float SnapScale(float scale) {
	for (int i = 0; i < 16; i++) {
		bool under = false;
		for (const float axis: {3840.0f, 2160.0f, 1920.0f, 1080.0f}) {
			const float px = axis * scale;
			under = under || (std::ceil(px) - px > 0.0f && std::ceil(px) - px < 0.02f);
		}
		if (!under) break;
		scale = std::nextafter(scale, 2.0f);
	}
	return scale;
}
// The size that the title makes of it. (A scale that means a whole size can be a hair off: SnapScale.)
inline std::pair<uint32_t, uint32_t> SizeOf(float scale, uint32_t output_w, uint32_t output_h) {
	const auto axis = [scale](uint32_t px) { return static_cast<uint32_t>(static_cast<double>(scale) * px + 1.0 / 64.0); };
	return {axis(output_w), axis(output_h)};
}
// The title's output, from a size that it renders at and the scale that it was given. NotSeen: it has chosen none yet, or is on its way to another one.
enum class Output : uint8_t { NotSeen, Is4K, Is1080 };
inline Output OutputOf(std::pair<uint32_t, uint32_t> size, float scale) {
	if (size.first == 0 || size.second == 0) return Output::NotSeen;
	return size == SizeOf(scale, 3840, 2160) ? Output::Is4K : size == SizeOf(scale, 1920, 1080) ? Output::Is1080 : Output::NotSeen;
}

} // namespace Loader::LiveRenderScale

#endif /* KYTY_LOADER_LIVE_RENDER_SCALE_H_ */
