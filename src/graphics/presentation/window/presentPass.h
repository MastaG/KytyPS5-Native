// The picture into the display's image as a compute pass: what Swapchain::RecordPresentCommands does with a blit or a draw, for the presenter's own queue
// (KYTY_PRESENT_QUEUE), which has neither. A picture alone: what is laid over it is drawn.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>

namespace Libs::Graphics {

class PresentPass {
public:
	explicit PresentPass(GraphicContext& graphics): m_graphics(graphics) {}
	~PresentPass(); // the GPU is done with it
	KYTY_CLASS_NO_COPY(PresentPass);

	// `from`: SHADER_READ_ONLY_OPTIMAL; `image` (view `to`, storage usage): of any contents, PRESENT_SRC afterwards. `rect`: where the picture goes, black
	// around it. `flags`: gpu_video_out_overlay.frag's. The image's acquisition is waited for at the transfer stage (Swapchain::Submit).
	void Record(vk::CommandBuffer command, vk::ImageView from, vk::Image image, vk::ImageView to, vk::Extent2D size, const vk::Rect2D& rect, uint32_t flags);

private:
	void Make();

	GraphicContext&         m_graphics;
	vk::DescriptorSetLayout m_descriptors = nullptr;
	vk::PipelineLayout      m_layout      = nullptr;
	vk::Pipeline            m_pipeline    = nullptr;
	vk::Sampler             m_sampler     = nullptr;
};

} // namespace Libs::Graphics
