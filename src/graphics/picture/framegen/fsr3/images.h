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
	vk::Rect2D          marked;         // a real frame: what lies there belongs to its scene, though the game's picture without HUD does not have it (KYTY_FRAME_MARK); empty: nothing
};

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

[[nodiscard]] bool MakeImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage);
void               FreeImage(GraphicContext& g, OwnedImage& i); // one that was never made: nothing
// One the frames are scaled through: made anew when it has another size or format than asked, once the GPU is idle.
[[nodiscard]] bool FitImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, bool storage = false);
vk::ImageView      MakeView(GraphicContext& g, const OwnedImage& i); // null: failed
void               WaitIdle(GraphicContext& g);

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

// The whole of `from` (TRANSFER_SRC_OPTIMAL) scaled to the whole of `to` (TRANSFER_DST_OPTIMAL), linear filter.
void Blit(vk::CommandBuffer command, vk::Image from, vk::Extent2D from_size, vk::Image to, vk::Extent2D to_size);
void CopyPlane(vk::CommandBuffer command, vk::Buffer from, const GuidePlane& plane, const OwnedImage& to); // TRANSFER_DST_OPTIMAL

} // namespace Picture::FrameGen::Fsr3
