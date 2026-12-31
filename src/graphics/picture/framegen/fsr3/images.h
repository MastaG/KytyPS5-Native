// The generator's Vulkan images: made, moved between layouts, copied, scaled and freed. What is in them is their owners' matter.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/base/base.h"

namespace Picture::FrameGen::Fsr3 {

using Libs::Graphics::GraphicContext;
using Guides = GuideFrame; // one frame's depth and motion in the guide buffer, its camera, and its picture without HUD if any

// A frame of the presenter's.
struct Target {
	vk::Image           image  = nullptr;
	vk::Format          format = vk::Format::eUndefined;
	vk::Extent2D        extent {};
	vk::ImageUsageFlags usage {};
	uint64_t            guides = 0; // a real frame: the boundary whose guides are its own (0: unknown, the newest; kNoGuides: it has none)
	bool                linear = false; // normalized linear SDR input to optical flow and interpolation
	vk::Rect2D          marked;         // a real frame: what lies there belongs to its scene, though the game's picture without HUD does not have it (KYTY_FKAT); empty: nothing
};

// On which of the presenter's queues the generator's commands run: on the graphics queue alone, or on any, now on this one and now on that one, and with nothing
// that a compute queue cannot do.
enum class Queues : uint8_t { Graphics, Any };

// An image of Kyty's own, with the layout it was last left in.
struct OwnedImage {
	Libs::Graphics::VulkanImage image;
	vk::ImageLayout             layout = vk::ImageLayout::eUndefined;
	VkImageCreateInfo           info {}; // as FidelityFX wants it

	explicit     operator bool() const { return image.image != nullptr; }
	vk::Image    Get() const { return image.image; }
	vk::Extent2D Extent() const { return {info.extent.width, info.extent.height}; }
	vk::Format   Format() const { return static_cast<vk::Format>(info.format); }
};

inline Size         SizeOf(vk::Extent2D e) { return {e.width, e.height}; }
inline Size         SizeOf(const GuidePlane& p) { return {p.width, p.height}; }
inline vk::Extent2D ExtentOf(Size s) { return {s.w, s.h}; }

VkImageCreateInfo InfoOf(vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage);

[[nodiscard]] bool MakeImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage, Queues queues);
void               FreeImage(GraphicContext& g, OwnedImage& i); // one that was never made: nothing
// One the frames are scaled through: made anew when it has another size or format than asked, once the GPU is idle.
[[nodiscard]] bool FitImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, Queues queues, bool storage = false);
vk::ImageView      MakeView(GraphicContext& g, const OwnedImage& i); // null: failed
void               WaitIdle(GraphicContext& g, Queues queues); // those the generator uses

// Who touches an image, on one side of a barrier.
struct Use {
	vk::PipelineStageFlags2 stage;
	vk::AccessFlags2        access;
};
inline constexpr Use kShaderRead {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead};
inline constexpr Use kShaderWrite {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite};
inline constexpr Use kShaderReadWrite {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite};
inline constexpr Use kCopyRead {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead};
inline constexpr Use kCopyWrite {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite};
inline constexpr Use kAnyRead {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryRead};
inline constexpr Use kAnyWrite {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite};
inline constexpr Use kAny {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite};

void Barrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to, Use before, Use after);
void Barrier(vk::CommandBuffer command, vk::Buffer buffer, Use before, Use after); // the whole buffer

// The whole of `from` (TRANSFER_SRC_OPTIMAL) scaled to the whole of `to` (TRANSFER_DST_OPTIMAL). On the graphics queue only: Scaler knows the other way.
void Blit(vk::CommandBuffer command, vk::Image from, vk::Extent2D from_size, vk::Image to, vk::Extent2D to_size, vk::Filter filter = vk::Filter::eLinear);
void CopyPlane(vk::CommandBuffer command, vk::Buffer from, const GuidePlane& plane, const OwnedImage& to); // TRANSFER_DST_OPTIMAL

} // namespace Picture::FrameGen::Fsr3
