#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETIMAGES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETIMAGES_H_

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/vrInput.h"

#include <cstdint>

// What two sources of headsets have in common that copy the title's pictures into images of their own (openxrHeadset.cpp, headsetAppLink.cpp).
namespace Libs::Vr {

// Pictures move from the title's thread to the source's through these. One is being written, one is the latest that was recorded, and one may be held by the
// source's thread until the GPU is done with it.
inline constexpr int HEADSET_IMAGES = 3;

// The one to write.
[[nodiscard]] constexpr int FreeImage(int held, int latest) {
	int index = 0;
	while (index == held || index == latest) {
		index++;
	}
	return index;
}

struct Access {
	vk::PipelineStageFlags2 stage;
	vk::AccessFlags2        access;
};
inline constexpr Access NO_ACCESS {vk::PipelineStageFlagBits2::eNone, vk::AccessFlagBits2::eNone};
inline constexpr Access TRANSFER {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eNone};
inline constexpr Access TRANSFER_READ {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead};
inline constexpr Access TRANSFER_WRITE {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite};
inline constexpr Access COLOR_ATTACHMENT {vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                          vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite};

inline void Barrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to, uint32_t layers, Access src, Access dst,
                    uint32_t from_family = VK_QUEUE_FAMILY_IGNORED, uint32_t to_family = VK_QUEUE_FAMILY_IGNORED) {
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = src.stage;
	barrier.srcAccessMask       = src.access;
	barrier.dstStageMask        = dst.stage;
	barrier.dstAccessMask       = dst.access;
	barrier.oldLayout           = from;
	barrier.newLayout           = to;
	barrier.srcQueueFamilyIndex = from_family;
	barrier.dstQueueFamilyIndex = to_family;
	barrier.image               = image;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
}

// Black, and still to be written.
inline void ClearBlack(vk::CommandBuffer command, vk::Image image) {
	vk::ClearColorValue black {};
	black.float32[3] = 1.0f;
	const vk::ImageSubresourceRange whole {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	command.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal, &black, 1, &whole);
	Barrier(command, image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eTransferDstOptimal, 1, TRANSFER_WRITE, TRANSFER_WRITE);
}

// All of `from` (transfer source) into a part of `to`.
[[nodiscard]] inline vk::ImageBlit BlitInto(vk::Extent3D from, vk::Offset3D corner, vk::Offset3D end) {
	vk::ImageBlit blit {};
	blit.srcSubresource = blit.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	blit.srcOffsets[1]                        = vk::Offset3D {static_cast<int32_t>(from.width), static_cast<int32_t>(from.height), 1};
	blit.dstOffsets[0]                        = corner;
	blit.dstOffsets[1]                        = end;
	return blit;
}

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETIMAGES_H_
