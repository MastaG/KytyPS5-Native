#ifndef KYTY_LOADER_LIVE_RENDER_SCALE_H_
#define KYTY_LOADER_LIVE_RENDER_SCALE_H_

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

} // namespace Loader::LiveRenderScale

#endif /* KYTY_LOADER_LIVE_RENDER_SCALE_H_ */
