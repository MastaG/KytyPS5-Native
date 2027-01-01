#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_POSTFXPASS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_POSTFXPASS_H_

#include "common/common.h"
#include "graphics/host_gpu/graphicContext.h"

#include <cstdint>
#include <string>

namespace Libs::Graphics {

// The post-processing pass (graphics/presentation/postFx.h, shader gpu_postfx.frag) on the present path: the
// swapchain draws the game's frame through it instead of blitting it while a post-processing value is set. Owns its
// pipelines, a 16-bit copy of the frame (debanding before sharpening; one, remade when the frame size changes) and
// the LUT (one 3D image of at most 65^3 texels, loaded once per run).
class PostFxPass final {
public:
	explicit PostFxPass(GraphicContext& graphics);
	~PostFxPass();
	KYTY_CLASS_NO_COPY(PostFxPass);

	// `source` (in eShaderReadOnlyOptimal, sampled) into `target` (in eColorAttachmentOptimal) over `rect`; `hdr`: the
	// source holds PQ values. Recorded where the frame's blit would be, after the target's letterbox clear.
	// False: there is no memory for what it needs, and nothing was recorded.
	[[nodiscard]] bool Record(vk::CommandBuffer command, vk::ImageView source, vk::Extent2D source_extent, bool hdr, vk::ImageView target,
	                          vk::Format target_format, vk::Extent2D target_extent, const vk::Rect2D& rect);

private:
	vk::Pipeline PipelineFor(vk::Format format); // null: no memory
	bool         EnsureCopy(vk::Extent2D extent);
	bool         MakeLut();
	void         UploadLut(vk::CommandBuffer command);
	void         ReadStats();
	void         WaitIdle();

	GraphicContext&         m_graphics;
	vk::Sampler             m_sampler     = nullptr;
	vk::DescriptorSetLayout m_set_layout  = nullptr;
	vk::PipelineLayout      m_layout      = nullptr;
	vk::Format              m_target_fmt  = vk::Format::eUndefined;
	vk::Pipeline            m_target_pipe = nullptr; // the swapchain's format (remade when it changes)
	vk::Pipeline            m_copy_pipe   = nullptr; // the 16-bit copy's
	VulkanImage             m_copy;
	vk::ImageView           m_copy_view = nullptr;
	VulkanImage             m_lut;
	vk::ImageView           m_lut_view       = nullptr;
	vk::Buffer              m_staging        = nullptr;
	vk::DeviceMemory        m_staging_memory = nullptr;
	bool                    m_right          = false; // what the constructor makes is there
	enum class Lut { No, Made, There } m_lut_state = Lut::No; // Made: its texels are not in it yet
	uint32_t                m_lut_n          = 1;
	float                   m_lut_min[3] {0.0f, 0.0f, 0.0f};
	float                   m_lut_max[3] {1.0f, 1.0f, 1.0f};
	bool                    m_have_lut = false;
	uint32_t                m_frame    = 0;
	// KYTY_POSTFX_STATS=1: GPU time of the pass from timestamps, logged every 600 frames.
	vk::QueryPool           m_queries = nullptr;
	uint32_t                m_written = 0; // the slots written once (bits)
	double                  m_sum_ms  = 0.0;
	double                  m_max_ms  = 0.0;
	uint32_t                m_samples = 0;
};

} // namespace Libs::Graphics

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_POSTFXPASS_H_ */
