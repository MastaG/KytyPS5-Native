// The guide buffer of frame generation: how large it is, where each part lies, and what frame generation holds with it.
#pragma once
#include "graphics/picture/base/base.h"

namespace Picture::FrameGen {

// Frame generation reads the depth and the motion vectors of a frame, reduced, and the picture before its HUD was drawn. All are plain rows of
// 4-byte elements in one buffer, made once: first the sets of planes, then the pictures without HUD, as many as sets.
struct GuideAsk {
	Size     render {};      // the largest the title renders at
	uint32_t lines  = 0;     // the most lines a plane has
	uint32_t sets   = 0;     // frames on their way at the same time
	uint32_t planes = 0;     // per set: depth and motion; with a calibration also the luminance of its colour input and of its output
	Size     without_hud {}; // the title's output; 0 x 0: this title has no picture without HUD
};
struct GuideLayout {
	Size     plane {};                    // the largest a plane can be
	uint32_t pitch       = 0;             // of a plane, in elements
	uint64_t plane_bytes = 0;             // set s, plane p: at (s * planes + p) * plane_bytes
	uint64_t hud_base = 0, hud_bytes = 0; // picture i without HUD: at hud_base + i * hud_bytes, its pitch its width
	uint64_t total = 0;
};
GuideLayout LayOutGuides(const GuideAsk&);

// The whole number a frame of `render` is divided by for its planes: the least that leaves at most `lines` lines and fits into `plane`, the
// size the buffer was made for (0 x 0: not made yet). The two can disagree: `lines` changes with the mode of frame generation, the buffer
// stays. At most 16: a render size that does not fit even then is the caller's to refuse.
uint32_t GuideFactor(Size render, uint32_t lines, Size plane);

// What frame generation holds, in MiB: FSR 3 at 4K (measured on PPSA38500: 470 to 580 in all).
struct Cost {
	long given_back = 0; // the presenter's part, which a pause or a switch to off frees
	long kept       = 0; // stays until the program ends, once made: the guide buffer, and one more frame in the presenter's pool
};
Cost CostOf(const GuideLayout&);

} // namespace Picture::FrameGen
