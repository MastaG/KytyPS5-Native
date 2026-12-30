// The images one interpolation reads besides the frames themselves: the game's depth and motion, the small copy optical flow looks at, and
// the frames without their HUD (this one's and the one before it).
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/scaler.h"
#include "graphics/picture/framegen/fsr3/settings.h"

namespace Picture::FrameGen::Fsr3 {

class FrameInputs {
public:
	FrameInputs(GraphicContext& graphics, const Settings& settings): g(graphics), settings(settings) {}

	// For frames of this size and format and guides up to `largest`. False: failed, and Free is due.
	[[nodiscard]] bool Make(vk::Format format, vk::Extent2D frame, vk::Extent2D largest);
	[[nodiscard]] bool MakeFlowCopy(vk::Format format);                    // if it is not there: Make leaves it out where the frame serves
	void               MakeWithoutHud(vk::Format format, vk::Extent2D frame); // frame generation runs without them too
	void               Free();                                             // once the GPU is idle
	bool               Made() const { return static_cast<bool>(depth); }

	// The guides out of `buffer`, and optical flow's copy if `with_flow_copy`, of the frame without its HUD if there is one, else of `real`
	// (TRANSFER_SRC_OPTIMAL). Leaves them in SHADER_READ_ONLY_OPTIMAL, the frame without HUD in TRANSFER_SRC_OPTIMAL until ReleaseWithoutHud.
	void Copy(vk::CommandBuffer command, vk::Buffer buffer, const Target& real, const Guides& guides, bool with_flow_copy, Scaler& scaler);
	void ReleaseWithoutHud(vk::CommandBuffer command, Use after); // to SHADER_READ_ONLY_OPTIMAL
	void NextFrame();                                             // before Copy: this frame's picture without HUD becomes the previous one's

	const OwnedImage& Depth() const { return depth; }
	const OwnedImage& Motion() const { return motion; }
	const OwnedImage& FlowCopy() const { return flow_copy; }
	vk::Extent2D      FlowExtent() const { return flow_extent; } // with or without the copy
	const OwnedImage* WithoutHud() const { return has_current ? &without_hud[turn] : nullptr; }
	const OwnedImage* PreviousWithoutHud() const { return has_previous ? &without_hud[turn ^ 1u] : nullptr; }
	Target            Source(const Target& real) const; // what is interpolated: the frame without its HUD, else `real`
	vk::Image         WithoutHudOfSize(vk::Extent2D size) const; // this frame's, for a dump: before it was scaled or after; null: none of that size

private:
	void CopyMarked(vk::CommandBuffer command, const Target& real);
	bool CopyWithoutHud(vk::CommandBuffer command, vk::Buffer buffer, vk::Extent2D size, const GuidePlane& plane, Scaler& scaler);

	Queues              Where() const { return settings.own_queue ? Queues::Any : Queues::Graphics; }
	vk::ImageUsageFlags Scaled() const { return settings.own_queue ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlags {}; } // what is scaled into has this too

	GraphicContext& g;
	const Settings& settings;
	OwnedImage      depth, motion, flow_copy;
	vk::Extent2D    flow_extent {};
	OwnedImage      without_hud[2]; // at the frame's size, used in turn
	OwnedImage      full;           // the one of the guide buffer before it is scaled to the frame's size
	unsigned        turn        = 0;
	bool            has_current = false, has_previous = false;
	bool            full_current = false; // `full` is this frame's
	bool            told_no_full = false;
};

} // namespace Picture::FrameGen::Fsr3
