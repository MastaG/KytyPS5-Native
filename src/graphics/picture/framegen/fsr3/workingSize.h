// Frame generation at a smaller size than the frames have (Settings::working_height): the frames are scaled down into images of this size,
// and the generated one back up.
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/report.h"
#include "graphics/picture/framegen/fsr3/scaler.h"

namespace Picture::FrameGen::Fsr3 {

class WorkingSize {
public:
	WorkingSize(GraphicContext& graphics, uint32_t height, bool exact, Health& health, Queues queues, Scaler& scaler)
	    : g(graphics), height(height), exact(exact), health(health), queues(queues), scaler(scaler) {}

	bool Takes(const Target& frame) const; // whether this frame is one to scale
	bool Made() const { return current || previous || output; }
	void Free(); // once the GPU is idle

	// A real frame's small copy, in the frame's layout. False, here and below: no memory (Health).
	[[nodiscard]] bool ShrinkCurrent(vk::CommandBuffer command, const Target& real, Target* small);      // TRANSFER_SRC_OPTIMAL
	[[nodiscard]] bool ShrinkPrevious(vk::CommandBuffer command, const Target& previous, Target* small); // SHADER_READ_ONLY_OPTIMAL
	// The current small copy to read (SHADER_READ_ONLY_OPTIMAL) and an image to generate into (GENERAL), then that image scaled into `to`
	// (GENERAL, and left so).
	[[nodiscard]] bool Open(vk::CommandBuffer command, const Target& real, const Target& to, Target* small, Target* generated);
	void               Close(vk::CommandBuffer command, const Target& to);

private:
	bool Fit(OwnedImage& image, vk::Format format, vk::Extent2D size, bool storage = false);
	bool Shrink(vk::CommandBuffer command, const Target& frame, vk::ImageLayout layout, OwnedImage& into, Target* small);

	GraphicContext& g;
	const uint32_t  height; // 0: never
	const bool      exact;  // a whole-number scale back up copies each pixel as a block
	Health&         health;
	const Queues    queues;
	Scaler&         scaler;
	OwnedImage      current, previous, output;
};

} // namespace Picture::FrameGen::Fsr3
