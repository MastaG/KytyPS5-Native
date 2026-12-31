#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURECOMPUTE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURECOMPUTE_H_

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/link/pictureValues.h"

namespace Libs::Link {

// What PicturePass draws, made by a compute shader, for the presenter's own queue, which draws nothing (KYTY_KYTYLINK_PASS). The same shader with the same values. One for all
// formats that Takes: it stores without naming one.
class PictureCompute {
public:
	// This device can write an image of this format so.
	[[nodiscard]] static bool Takes(const Graphics::GraphicContext& graphics, vk::Format format) { return graphics.WritesWithoutFormat(format); }

	explicit PictureCompute(Graphics::GraphicContext& graphics);
	~PictureCompute(); // (the GPU has done with it)
	KYTY_CLASS_NO_COPY(PictureCompute);
	[[nodiscard]] bool IsRight() const { return m_pipeline != nullptr; } // false: there was no memory for it, and it cannot be used

	// All of `target` (eGeneral, storage usage, `whole` in size; its former writers are waited for by compute shaders): the source in the upper left corner, `shown` in size, and black
	// beside it. What follows waits for eShaderStorageWrite of eComputeShader.
	void Record(vk::CommandBuffer command, const PictureToMake& source, vk::ImageView target, Size whole, Size shown, bool hdr) const;

private:
	Graphics::GraphicContext& m_graphics;
	vk::Sampler               m_sampler;
	vk::DescriptorSetLayout   m_set;
	vk::PipelineLayout        m_layout;
	vk::Pipeline              m_pipeline;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTURECOMPUTE_H_
