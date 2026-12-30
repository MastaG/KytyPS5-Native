#include "graphics/picture/framegen/mako/historyImages.h"

namespace Picture::FrameGen::Mako {

const char* HistoryImages::Create(vk::Extent2D extent, vk::Format format, bool with_image2) {
	m_prepared = false;
	for (size_t i = 0; i < m_images.size(); i++) {
		if (i == 2 && !with_image2) continue;
		auto&               out = m_images[i];
		vk::ImageCreateInfo info {};
		info.imageType     = vk::ImageType::e2D;
		info.extent        = vk::Extent3D {extent.width, extent.height, 1};
		info.mipLevels     = 1;
		info.arrayLayers   = 1;
		info.format        = format;
		info.tiling        = vk::ImageTiling::eOptimal;
		info.initialLayout = vk::ImageLayout::eUndefined;
		info.usage         = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc |
		             vk::ImageUsageFlagBits::eTransferDst; // (dst: the real frame into image 2)
		info.sharingMode = vk::SharingMode::eExclusive;
		if (m_both_queues) m_graphics.ShareWithPresentQueue(info);
		info.samples     = vk::SampleCountFlagBits::e1;
		if (!m_graphics.CreateImage(info, out.image)) return "history images";
		vk::ImageViewCreateInfo view {};
		view.image            = out.image.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = format;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		const auto made       = m_graphics.device.createImageView(view);
		if (made.result != vk::Result::eSuccess) return "history views";
		out.view = made.value;
	}
	return nullptr;
}

void HistoryImages::Destroy() {
	for (auto& i: m_images) {
		if (i.view) m_graphics.device.destroyImageView(i.view);
		i.view = nullptr;
		if (i.image.image) m_graphics.DeleteImage(i.image);
	}
}

void HistoryImages::Prepare(vk::CommandBuffer command) {
	if (m_prepared) return;
	std::array<vk::ImageMemoryBarrier, 3> first {};
	const uint32_t                        images = Has(2) ? 3 : 2;
	for (uint32_t i = 0; i < images; i++) {
		first[i].srcAccessMask       = {};
		first[i].dstAccessMask       = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eShaderRead;
		first[i].oldLayout           = vk::ImageLayout::eUndefined;
		first[i].newLayout           = vk::ImageLayout::eGeneral;
		first[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		first[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		first[i].image               = Image(i);
		first[i].subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eComputeShader, {}, {}, {},
	                        vk::ArrayProxy<const vk::ImageMemoryBarrier>(images, first.data()));
	m_prepared = true;
}

} // namespace Picture::FrameGen::Mako
