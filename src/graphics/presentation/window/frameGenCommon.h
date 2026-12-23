// What the two cadences of frame generation (frameGenFixed.h, frameGenDynamic.h) share: the presenter as they see it, the generators, what is
// counted and logged.
#pragma once
#include "graphics/picture/framegen/paceLog.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/picture/framegen/shownCounts.h"
#include "graphics/presentation/window/frameGen.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <functional>

namespace Libs::Graphics {

// What frame generation uses of the presenter, whose lock (present_mutex) is held at every call.
struct FrameGenHost {
	GraphicContext&                        graphics;
	CommandScheduler&                      scheduler;
	FramePool&                             frames;
	Presenter::Layer&                      main;       // the main bus's picture; its frame belongs to the layer
	std::function<void()>                  present;    // the layers go to the display
	std::function<void(Presenter::Frame&)> draw_ahead; // draws the swapchain image of a frame that is shown next
	Picture::FrameGen::PaceSettings        pace;
	std::function<void(bool)>              room; // at 2x the display has no refresh for a second picture a frame of the game's (false), or has it again
};

struct FrameGenCommon {
	explicit FrameGenCommon(FrameGenHost presenter);

	FrameGenHost                   host;
	FrameGen::Generators           generators;
	Picture::FrameGen::ShownCounts counts;
	Picture::FrameGen::PaceLog     log;

	// A frame of the pool for a generated picture to go with `real`: its size, format and encoding.
	Presenter::Frame& NewGenerated(const Presenter::Frame& real);
	void              PutUp(Presenter::Frame& frame); // on the main layer, whose frame goes back to the pool, and to the display
	void              CountShown(bool generated); // and the line of every 5 seconds
};

namespace FrameGen {

// A generator reads frames through a sampler, and a blank one shows nothing of the game.
[[nodiscard]] inline bool CanBeInput(const Presenter::Frame& f) {
	return !f.blank && static_cast<bool>(f.image.usage & vk::ImageUsageFlagBits::eSampled);
}
[[nodiscard]] inline bool CanBeOutput(const Presenter::Frame& f) {
	return static_cast<bool>(f.image.usage & vk::ImageUsageFlagBits::eStorage);
}
[[nodiscard]] inline Picture::FrameGen::Look LookOf(const Presenter::Frame& f) {
	return {{f.image.extent.width, f.image.extent.height}, static_cast<uint32_t>(f.image.format), f.source_flags};
}
[[nodiscard]] inline vk::Extent2D ExtentOf(const Presenter::Frame& f) {
	return {f.image.extent.width, f.image.extent.height};
}
// The same frame as each generator is told of it.
[[nodiscard]] inline Picture::FrameGen::Fsr3::Target Fsr3Real(const Presenter::Frame& f) {
	return {f.image.image, f.image.format, ExtentOf(f), f.image.usage, f.fg_boundary, f.IsLinear()};
}
[[nodiscard]] inline Picture::FrameGen::Fsr3::Target Fsr3Output(const Presenter::Frame& f) {
	return {f.image.image, f.image.format, ExtentOf(f), f.image.usage};
}
[[nodiscard]] inline Picture::FrameGen::Mako::FrameRef MakoReal(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, f.fg_boundary};
}
[[nodiscard]] inline Picture::FrameGen::Mako::FrameRef MakoOutput(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, 0, f.image.image};
}

} // namespace FrameGen
} // namespace Libs::Graphics
