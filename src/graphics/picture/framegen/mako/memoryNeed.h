// What MAKO FG will take of the memory, before it is started: for whoever decides whether it fits. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/settings.h"

namespace Picture::FrameGen::Mako {

// Kyty's runtime, for frames of `frame`, depth and motion of `guides`, and a title with pictures without HUD (or not). Its images and buffers
// and FidelityFX's optical flow; not the guide buffer, the generated frames, shader code and what the driver adds. The frames' format makes no
// difference: both that are taken have 4 bytes a pixel.
uint64_t RuntimeBytesFor(const RuntimeSettings& settings, Size frame, Size guides, bool without_hud);

// MAKO FG's own program: the three images it shares with Kyty, and what the program itself was measured to hold (PPSA38500 at 4K, 2026-12-18:
// 327 to 356 MB resident). Nothing tells how that goes with the frames' size, so it counts in full at every size.
uint64_t ProgramBytesFor(Size frame);
// The same, started again where one has just ended: what such an end gives back, and so what the next one takes. Less, for of what is resident a part is files, which
// are no memory that is lacking. 43 ends in play (PPSA38500 at 4K, 2026-12-29 and 30) gave at most 293 MiB back to the GPU's window, the three images among them,
// and 20 together with the title (PPSA21564, PPSA03671, PPSA38500) at most 296; more only where an upscaler went with it. All were at the usual motion settings and
// with one picture between two: other sizes and settings were not measured.
uint64_t ProgramAgainBytesFor(Size frame);

// The HUD mask as MAKO FG's compositor reads it: one byte a pixel, then two planes of one bit a pixel; rows of whole 4-byte words.
constexpr uint64_t MaskBytes(Size frame) {
	return (uint64_t {(frame.w + 3) / 4} + 2 * uint64_t {(frame.w + 31) / 32}) * frame.h * 4;
}

} // namespace Picture::FrameGen::Mako
