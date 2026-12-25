// Whether the images of a frame fit into the upscaler's own, which were laid out when it started.
#pragma once
#include <array>
#include <atomic>
#include <optional>

#include "graphics/picture/adapters/capturedFrame.h"

namespace Picture::Adapters {

using Planes = std::array<Gpu::LinearPlane, kResCount>; // the upscaler's images by role: what each can hold; 0 bytes: there is none

// What a title's images may be besides plain copies of the upscaler's formats.
struct FitRules {
	bool     motion_rebuilt   = false; // a program of its own reads the motion image, whatever its format
	bool     motion_in_rgba   = false; // the motion image may have four channels of 16 bits, of which two count
	uint32_t scene_format     = 0;     // the last pass's scene may have this format: its copy converts it; 0: no such format
	bool     masks_optional   = false; // a mask the game does not have is cleared instead
	bool     output_as_target = false; // the upscaler's output was made as large as the game's: a larger one does not fit, it is not stretched
};

// The part of each image that this frame uses: the image's own size, and for what is rendered at most the render size.
void SetExtents(CapturedFrame& s);

// One image: present, of a form its copy takes, and not larger than the plane.
bool Fits(const CapturedFrame& s, unsigned role, const Planes& have, const FitRules& rules);

struct FrameFit {
	bool ok        = false; // every image fits: the upscaler can take the frame
	bool stretched = false; // its output is smaller than the game's, and is stretched to it
	bool inputs_ok = false; // ends a row of misfits, whatever became of the output
	struct TooSmall {
		bool output = false;
		Size need, have;
	};
	std::optional<TooSmall> too_small; // it was only the size: larger images would do
};
FrameFit CheckFit(const CapturedFrame& s, const Planes& have, const FitRules& rules);

// Frames in a row whose images did not fit, for the player: he chose an upscaler that takes none of them.
class Misfits { // Lasting: any thread
public:
	void               Note(bool fits) { in_a_row_.store(fits ? 0 : in_a_row_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
	[[nodiscard]] bool Lasting() const { return in_a_row_.load(std::memory_order_relaxed) >= kLasting; }

private:
	static constexpr unsigned kLasting = 120;

	std::atomic<unsigned> in_a_row_ {0};
};

// For a frame whose render size is above the upscaler's: what its colour image would need.
FrameFit::TooSmall WholeColour(const CapturedFrame& s, const Planes& have);
// Whether plain scaling can take the game's scene to its output: 16-bit float images both.
bool CanStretchScene(const CapturedFrame& s);

} // namespace Picture::Adapters
