// One frame as the generators get it: where its images lie in the guide buffer, and the numbers that go with them.
#pragma once
#include <cstdint>

namespace Picture::FrameGen {

// Asked for in place of a frame's number: this picture has no guides, take none. Not 0, which says that nobody knows and gets the newest ones.
inline constexpr uint64_t kNoGuides = ~0ull;

struct GuidePlane {
	uint64_t offset = 0;                       // in the guide buffer
	uint32_t width = 0, height = 0, pitch = 0; // of this frame; the pitch in elements of 4 bytes
};
// Whether a picture without HUD can stand for a frame of this size: as large, or smaller in the same shape (to a pixel), as an upscaler leaves it to the title's last pass to scale.
// One of another shape was not stretched over the whole frame (black bars): scaled so, all of it would differ from the real frame, and be taken for HUD.
[[nodiscard]] constexpr bool CanBeScaledTo(const GuidePlane& hudless, uint32_t width, uint32_t height) {
	if (hudless.width == 0 || hudless.height == 0 || hudless.width > width || hudless.height > height) return false;
	const uint64_t a = uint64_t {hudless.width} * height, b = uint64_t {hudless.height} * width;
	return (a > b ? a - b : b - a) <= (width > height ? width : height);
}
struct GuideFrame {
	uint64_t seq = 0; // the frame's number, the one its upscaling has
	int      set = -1;
	// R32_FLOAT and R16G16_FLOAT at 1/factor of the render size: the nearest depth of each block, and the motion vector there. The vectors'
	// scale and the jitter are for this size.
	GuidePlane depth {}, motion {};
	uint32_t   capacity_w = 0, capacity_h = 0; // the largest plane any frame can have
	uint32_t   render_w = 0, render_h = 0, factor = 1;
	uint32_t   output_w = 0, output_h = 0;
	float      jitter[2] {}, mv_scale[2] {}, near_plane = 0, far_plane = 0, fov_y = 0, frame_ms = 0;
	bool       reset = false; // nothing of the previous frames belongs to this one
	// The frame without its HUD in the display's format: R8G8B8A8, or A2B10G10R10 for a 2_10_10_10 display. Its size can be another than the
	// display's (an upscaler's output below it). Only with hudless_ok.
	GuidePlane hudless {};
	bool       hudless_ok = false;
};

// The guides of the game's frames as a generator gets at them, filled in presentation/window/frameGenGuides.h. PRESENT.
struct GuideSource {
	// The newest complete set after frame `after`, or the one of `wanted` when that is not 0. Every set taken goes back once.
	bool (*take)(uint64_t after, GuideFrame* out, uint64_t wanted) = nullptr;
	void (*release)(int set)                                       = nullptr;
	// The buffer they are in: a new file descriptor, the caller's, or -1 while there is none. `number`: which buffer it is.
	int (*buffer_fd)(uint64_t* bytes, uint64_t* number) = nullptr;
	uint32_t (*depth_flags)() = nullptr; // the game's depth: bit 0 inverted, bit 1 infinite far plane. Asked at every frame: it can become known late
	bool (*has_hudless)()     = nullptr; // whether its frames can come without their HUD
};

} // namespace Picture::FrameGen
