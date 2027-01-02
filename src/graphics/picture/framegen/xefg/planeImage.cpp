#include "graphics/picture/framegen/xefg/planeImage.h"

namespace Picture::FrameGen::Xefg {

bool PlaneImage::Create(Libs::Graphics::GraphicContext& graphics, vk::Format format, Size size, vk::ImageUsageFlags usage, bool both_queues) {
	vk::ImageCreateInfo info {};
	info.imageType     = vk::ImageType::e2D;
	info.format        = format;
	info.extent        = vk::Extent3D {size.w, size.h, 1};
	info.mipLevels     = 1;
	info.arrayLayers   = 1;
	info.samples       = vk::SampleCountFlagBits::e1;
	info.tiling        = vk::ImageTiling::eOptimal;
	info.usage         = usage | vk::ImageUsageFlagBits::eSampled;
	info.sharingMode   = vk::SharingMode::eExclusive;
	info.initialLayout = vk::ImageLayout::eUndefined;
	if (both_queues) graphics.ShareWithPresentQueue(info);
	prepared_ = false;
	size_     = size;
	if (!graphics.CreateImage(info, image_)) return false;
	vk::ImageViewCreateInfo view {};
	view.image            = image_.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = format;
	view.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	const auto made       = graphics.device.createImageView(view);
	if (made.result != vk::Result::eSuccess) return false;
	view_ = made.value;
	return true;
}

void PlaneImage::Destroy(Libs::Graphics::GraphicContext& graphics) {
	if (view_) graphics.device.destroyImageView(view_);
	view_ = nullptr;
	if (image_.image) graphics.DeleteImage(image_);
	size_ = {};
}

void PlaneImage::Prepare(vk::CommandBuffer command) {
	if (prepared_ || !view_) return;
	vk::ImageMemoryBarrier first {};
	first.dstAccessMask       = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
	first.oldLayout           = vk::ImageLayout::eUndefined;
	first.newLayout           = vk::ImageLayout::eGeneral;
	first.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	first.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	first.image               = image_.image;
	first.subresourceRange    = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, first);
	prepared_ = true;
}

} // namespace Picture::FrameGen::Xefg
