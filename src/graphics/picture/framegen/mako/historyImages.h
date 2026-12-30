// The images History speaks of: two or three at the frame's size and format, always in GENERAL layout once prepared.
#pragma once
#include "graphics/host_gpu/graphicContext.h"

#include <array>

namespace Picture::FrameGen::Mako {

class HistoryImages {
public:
	HistoryImages(Libs::Graphics::GraphicContext& graphics, bool both_queues): m_graphics(graphics), m_both_queues(both_queues) {} // (as GpuBuffer's)

	const char* Create(vk::Extent2D extent, vk::Format format, bool with_image2); // null: made; else what could not be
	void        Destroy();                                                       // the GPU is done with them
	void        Prepare(vk::CommandBuffer command);                              // before the first use of new ones

	bool          Has(uint32_t i) const { return static_cast<bool>(m_images[i].view); }
	vk::Image     Image(uint32_t i) const { return m_images[i].image.image; }
	vk::ImageView View(uint32_t i) const { return m_images[i].view; }

private:
	struct Entry {
		Libs::Graphics::VulkanImage image;
		vk::ImageView               view = nullptr;
	};
	Libs::Graphics::GraphicContext& m_graphics;
	const bool                      m_both_queues;
	std::array<Entry, 3>            m_images {};
	bool                            m_prepared = false;
};

} // namespace Picture::FrameGen::Mako
