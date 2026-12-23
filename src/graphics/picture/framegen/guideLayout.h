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
	uint32_t planes      = 0;             // per set
	uint64_t plane_bytes = 0;
	Size     without_hud {};              // the largest a picture without HUD can be; its pitch is its width
	uint64_t hud_base = 0, hud_bytes = 0; // where the pictures begin, and what each takes
	uint64_t total = 0;

	[[nodiscard]] uint64_t PlaneAt(int set, uint32_t which) const { return (static_cast<uint64_t>(set) * planes + which) * plane_bytes; }
	[[nodiscard]] uint64_t PictureAt(int i) const { return hud_base + static_cast<uint64_t>(i) * hud_bytes; }
};
GuideLayout LayOutGuides(const GuideAsk&);

// The most lines a plane may have. `title_lines`: what the title's profile allows, its calibration needs them all. Otherwise at most 720: more
// did not make better pictures (full resolution gave speckled ones on PPSA38500). `chosen`: the player's number for a generator that builds its
// own flow at the size of the guides, for which the title's limit does not count; 0: none.
uint32_t GuideLines(bool calibrating, uint32_t title_lines, uint32_t chosen);

// The whole number a frame of `render` is divided by for its planes: the least that leaves at most `lines` lines and fits into `plane`, the
// size the buffer was made for (0 x 0: not made yet). The two can disagree: `lines` changes with the mode of frame generation, the buffer
// stays. At most 16: a render size that does not fit even then is the caller's to refuse.
uint32_t GuideFactor(Size render, uint32_t lines, Size plane);
Size     Reduced(Size full, uint32_t factor); // rounded up

// What frame generation holds, in MiB: FSR 3 at 4K (measured on PPSA38500: 470 to 580 in all).
struct Cost {
	long given_back = 0; // the presenter's part, which a pause or a switch to off frees
	long kept       = 0; // stays until the program ends, once made: the guide buffer, and one more frame in the presenter's pool

	[[nodiscard]] long ToStart(bool made) const { return given_back + (made ? 0 : kept); } // what a start or a resume takes
};
Cost CostOf(const GuideLayout&);

} // namespace Picture::FrameGen
