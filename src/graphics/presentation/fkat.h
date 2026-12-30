#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_FKAT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_FKAT_H_

#include "graphics/host_gpu/graphicContext.h"

#include <array>
#include <cstdint>
#include <span>

// KYTY_FKAT=1 (diagnostic, off by default): each picture that is put up says itself which one it is, in a strip of black and white blocks at its upper edge and in every piece of a bar over
// the whole height at the left one, so that a picture made of two can be told. The pace log has a line for each. docs/FKAT.md. What the marks look like and how they are read is KytyLink's
// (3rdparty/kytylink, protocol/fkat.h), whose app reads them: a build without it has none, and says so (link/linkOff.cpp).
namespace Libs::Graphics {

// Which picture this is. Without the switch all of it stays as it is here.
struct FkatMark {
	uint32_t frame  = 0; // the title's, counted from 1 on; of a generated picture the later one of the two it lies between. 0: nobody marks this one
	uint32_t before = 0; // of a generated one: so many frames before that one is the earlier one. 0: it is the title's own
	float    phase  = 0; // of a generated one: where between the two, from 0 to 1
	uint64_t at_us  = 0; // the flip of the title's frame, when it was copied; a generated one's when it was put up. CLOCK_MONOTONIC
	uint64_t shown  = 0; // counted as they are put up; 0: not yet
	vk::Rect2D area;     // of the title's: where the strip lies

	[[nodiscard]] bool Is() const { return frame != 0; }
	[[nodiscard]] bool IsGenerated() const { return before != 0; }
	// Of a picture made between these two.
	[[nodiscard]] static FkatMark Between(const FkatMark& earlier, const FkatMark& later, float phase) {
		return earlier.Is() && later.frame > earlier.frame ? FkatMark {.frame = later.frame, .before = later.frame - earlier.frame, .phase = phase} : FkatMark {};
	}
};

namespace Fkat {

[[nodiscard]] bool On(); // read once
[[nodiscard]] FkatMark OfTitle(vk::Extent2D size); // of its next frame

enum class Part : uint8_t {
	Ground, // all of the strip in black, and the bar in it that moves: into the title's frames, before a generator has them
	Blocks  // which one it is: the blocks of the strip, and the bar at the edge
};
// What lies where, in rectangles of one colour: what the draws fill and what the compute pass fills (window/markPass.h). One step over the other, black, then white, then the
// stripe beside the bar.
struct Fills {
	static constexpr size_t MOST = 256; // (link/fkat.cpp checks that they fit)
	struct Step {
		uint32_t             from = 0, count = 0; // of `rects`
		std::array<float, 4> colour {};           // as the numbers in the image mean it
	};
	std::array<vk::Rect2D, MOST> rects;
	std::array<Step, 3>          steps;
	uint32_t                     step_count = 0; // 0: there is no room for marks

	[[nodiscard]] std::span<const vk::Rect2D> Of(const Step& step) const { return std::span(rects).subspan(step.from, step.count); }
};
// `where`: of the image. `source_flags`: what the numbers in it mean (VideoOutSourceFlags).
[[nodiscard]] Fills FillsOf(vk::Rect2D where, uint32_t source_flags, const FkatMark& mark, Part part);
// Into `where` of an image that is a colour attachment in eColorAttachmentOptimal, all of whose writers are waited for. `source_flags`: what the numbers in it mean (VideoOutSourceFlags).
void Draw(vk::CommandBuffer command, vk::ImageView image, vk::Rect2D where, uint32_t source_flags, const FkatMark& mark, Part part);

} // namespace Fkat
} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_FKAT_H_
