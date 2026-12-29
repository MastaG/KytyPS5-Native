#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_FRAMEMARKS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_FRAMEMARKS_H_

#include "graphics/host_gpu/graphicContext.h"

#include <cstdint>

// KYTY_FRAME_MARK=1 (diagnostic, off by default): each picture that is put up says itself which one it is, in a strip of black and white blocks at its upper edge, and the pace log has a
// line for each. docs/FRAME-MARKS.md. What the strip looks like and how it is read is KytyLink's (3rdparty/kytylink, protocol/frameMark.h), whose app reads it: a build without
// it has no strip, and says so (link/linkOff.cpp).
namespace Libs::Graphics {

// Which picture this is. Without the switch all of it stays as it is here.
struct PictureMark {
	uint32_t frame  = 0; // the title's, counted from 1 on; of a generated picture the later one of the two it lies between. 0: nobody marks this one
	uint32_t before = 0; // of a generated one: so many frames before that one is the earlier one. 0: it is the title's own
	float    phase  = 0; // of a generated one: where between the two, from 0 to 1
	uint64_t at_us  = 0; // the flip of the title's frame, when it was copied; a generated one's when it was put up. CLOCK_MONOTONIC
	uint64_t shown  = 0; // counted as they are put up; 0: not yet
	vk::Rect2D area;     // of the title's: where the strip lies

	[[nodiscard]] bool Is() const { return frame != 0; }
	[[nodiscard]] bool IsGenerated() const { return before != 0; }
	// Of a picture made between these two.
	[[nodiscard]] static PictureMark Between(const PictureMark& earlier, const PictureMark& later, float phase) {
		return earlier.Is() && later.frame > earlier.frame ? PictureMark {.frame = later.frame, .before = later.frame - earlier.frame, .phase = phase} : PictureMark {};
	}
};

namespace FrameMarks {

[[nodiscard]] bool On(); // read once
[[nodiscard]] PictureMark OfTitle(vk::Extent2D size); // of its next frame

enum class Part : uint8_t {
	Ground, // all of the strip in black, and the bar that moves: into the title's frames, before a generator has them
	Blocks  // which one it is
};
// Into `where` of an image that is a colour attachment in eColorAttachmentOptimal, all of whose writers are waited for. `source_flags`: what the numbers in it mean (VideoOutSourceFlags).
void Draw(vk::CommandBuffer command, vk::ImageView image, vk::Rect2D where, uint32_t source_flags, const PictureMark& mark, Part part);

} // namespace FrameMarks
} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_FRAMEMARKS_H_
