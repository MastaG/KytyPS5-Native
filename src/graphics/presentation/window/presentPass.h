// The picture into the display's image as a compute pass: what Swapchain::RecordPresentCommands does with a blit or a draw, for the presenter's own queue
// (KYTY_PRESENT_QUEUE), which has neither. With the performance overlay's panel over it; anything else that is laid on is drawn.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/window/markPass.h"
#include "graphics/presentation/window/overlayPanel.h"

#include <cstdint>
#include <optional>

namespace Libs::Graphics {

class PresentPass {
public:
	explicit PresentPass(GraphicContext& graphics): m_graphics(graphics) {}
	~PresentPass(); // the GPU is done with it
	KYTY_CLASS_NO_COPY(PresentPass);

	// `from`: SHADER_READ_ONLY_OPTIMAL; `image` (view `to`, storage usage): of any contents, PRESENT_SRC afterwards. `rect`: where the picture goes, black
	// around it. `marks`, with `fills`: KYTY_FKAT's, once more over the panel. `flags`: gpu_video_out_overlay.frag's. The image's acquisition is waited for at the transfer stage (Swapchain::Submit).
	void Record(vk::CommandBuffer command, vk::ImageView from, vk::Image image, vk::ImageView to, vk::Extent2D size, const vk::Rect2D& rect, uint32_t flags,
	            const std::optional<OverlayPanel::Shown>& panel, const MarkPass* marks = nullptr, const Fkat::Fills* fills = nullptr);

private:
	void Make();

	GraphicContext&         m_graphics;
	vk::DescriptorSetLayout m_descriptors = nullptr;
	vk::PipelineLayout      m_layout      = nullptr;
	vk::Pipeline            m_pipeline    = nullptr;
	vk::Sampler             m_sampler     = nullptr;
};

} // namespace Libs::Graphics
