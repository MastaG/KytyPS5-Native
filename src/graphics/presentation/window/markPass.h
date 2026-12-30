// The marks of KYTY_FKAT by a compute pass, for the queues that draw nothing: the same rectangles in the same colours as Fkat::Draw's (KYTY_FKAT_PASS).
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/fkat.h"

namespace Libs::Graphics {

class MarkPass {
public:
	// Marks are put into the pictures, and the switch says that a pass does it.
	[[nodiscard]] static bool Wanted();
	// This device can write an image of this format so.
	[[nodiscard]] static bool Takes(const GraphicContext& graphics, vk::Format format);

	explicit MarkPass(GraphicContext& graphics);
	~MarkPass(); // the GPU is done with it
	KYTY_CLASS_NO_COPY(MarkPass);

	// Any thread, each into its own command buffer. `image`: a view of an image with storage usage in eGeneral, all of whose writers are waited for by compute shaders. What
	// follows waits for eShaderStorageWrite of eComputeShader.
	void Record(vk::CommandBuffer command, vk::ImageView image, const Fkat::Fills& fills) const;

private:
	GraphicContext&         m_graphics;
	vk::DescriptorSetLayout m_descriptors = nullptr;
	vk::PipelineLayout      m_layout      = nullptr;
	vk::Pipeline            m_pipeline    = nullptr;
};

} // namespace Libs::Graphics
