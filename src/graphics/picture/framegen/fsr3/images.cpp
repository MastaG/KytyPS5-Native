#include "graphics/picture/framegen/fsr3/images.h"

namespace Picture::FrameGen::Fsr3 {
namespace {

constexpr vk::ImageSubresourceLayers kColor {vk::ImageAspectFlagBits::eColor, 0, 0, 1};

vk::Offset3D Corner(vk::Extent2D e) {
	return {static_cast<int32_t>(e.width), static_cast<int32_t>(e.height), 1};
}

vk::ImageCreateInfo Describe(vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage) {
	vk::ImageCreateInfo info {};
	info.imageType     = vk::ImageType::e2D;
	info.format        = format;
	info.extent        = vk::Extent3D {extent.width, extent.height, 1};
	info.mipLevels     = 1;
	info.arrayLayers   = 1;
	info.samples       = vk::SampleCountFlagBits::e1;
	info.tiling        = vk::ImageTiling::eOptimal;
	info.usage         = usage;
	info.sharingMode   = vk::SharingMode::eExclusive;
	info.initialLayout = vk::ImageLayout::eUndefined;
	return info;
}

} // namespace

VkImageCreateInfo InfoOf(vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage) {
	return static_cast<VkImageCreateInfo>(Describe(format, extent, usage));
}

bool MakeImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage, Queues queues) {
	auto info = Describe(format, extent, usage);
	if (queues == Queues::Any) g.ShareWithPresentQueue(info);
	if (!g.CreateImage(info, i.image)) return false;
	i.layout = vk::ImageLayout::eUndefined;
	i.info   = InfoOf(format, extent, usage);
	return true;
}

void FreeImage(GraphicContext& g, OwnedImage& i) {
	if (i) g.DeleteImage(i.image);
	i.layout = vk::ImageLayout::eUndefined;
}

bool FitImage(GraphicContext& g, OwnedImage& i, vk::Format format, vk::Extent2D extent, Queues queues, bool storage) {
	if (i && i.Extent() == extent && i.Format() == format) return true;
	if (i) {
		WaitIdle(g, queues);
		FreeImage(g, i);
	}
	return MakeImage(g, i, format, extent,
	                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled |
	                     (storage ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlags {}),
	                 queues);
}

vk::ImageView MakeView(GraphicContext& g, const OwnedImage& i) {
	vk::ImageViewCreateInfo info {};
	info.image            = i.Get();
	info.viewType         = vk::ImageViewType::e2D;
	info.format           = i.Format();
	info.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	const auto view       = g.device.createImageView(info);
	return view.result == vk::Result::eSuccess ? view.value : vk::ImageView {};
}

void WaitIdle(GraphicContext& g, Queues queues) {
	{
		Common::LockGuard lock(g.queue_mutex);
		(void)g.queue.waitIdle();
	}
	if (queues == Queues::Graphics || g.present_queue == nullptr) return;
	Common::LockGuard lock(g.present_queue_mutex);
	(void)g.present_queue.waitIdle();
}

void Barrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to, Use before, Use after) {
	vk::ImageMemoryBarrier2 b {};
	b.srcStageMask        = before.stage;
	b.srcAccessMask       = before.access;
	b.dstStageMask        = after.stage;
	b.dstAccessMask       = after.access;
	b.oldLayout           = from;
	b.newLayout           = to;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image               = image;
	b.subresourceRange    = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo d {};
	d.imageMemoryBarrierCount = 1;
	d.pImageMemoryBarriers    = &b;
	command.pipelineBarrier2(d);
}

void Barrier(vk::CommandBuffer command, vk::Buffer buffer, Use before, Use after) {
	vk::BufferMemoryBarrier2 b {};
	b.srcStageMask        = before.stage;
	b.srcAccessMask       = before.access;
	b.dstStageMask        = after.stage;
	b.dstAccessMask       = after.access;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.buffer              = buffer;
	b.offset              = 0;
	b.size                = VK_WHOLE_SIZE;
	vk::DependencyInfo d {};
	d.bufferMemoryBarrierCount = 1;
	d.pBufferMemoryBarriers    = &b;
	command.pipelineBarrier2(d);
}

void Blit(vk::CommandBuffer command, vk::Image from, vk::Extent2D from_size, vk::Image to, vk::Extent2D to_size, vk::Filter filter) {
	vk::ImageBlit b {};
	b.srcSubresource = b.dstSubresource = kColor;
	b.srcOffsets[1]                     = Corner(from_size);
	b.dstOffsets[1]                     = Corner(to_size);
	command.blitImage(from, vk::ImageLayout::eTransferSrcOptimal, to, vk::ImageLayout::eTransferDstOptimal, b, filter);
}

void CopyPlane(vk::CommandBuffer command, vk::Buffer from, const GuidePlane& plane, const OwnedImage& to) {
	vk::BufferImageCopy region {};
	region.bufferOffset     = plane.offset;
	region.bufferRowLength  = plane.pitch;
	region.imageSubresource = kColor;
	region.imageExtent      = vk::Extent3D {plane.width, plane.height, 1};
	command.copyBufferToImage(from, to.Get(), vk::ImageLayout::eTransferDstOptimal, 1, &region);
}

} // namespace Picture::FrameGen::Fsr3
