// The HUD of a title with a picture without it, which LSFG must not move with the scene: that picture goes to the model in the real frame's place
// (makoHudless.comp), and what the real frame has beside it goes back on the generated one (makoHudPaste.comp). Both shaders are those of Kyty's runtime for
// MAKO FG's model; there they stand among its passes (mako/passes.h), which are made with that model.
#pragma once
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/mako/vulkanFunctions.h"

#include <cstdint>
#include <initializer_list>
#include <span>
#include <variant>

namespace Picture::FrameGen::Lsfg {

class HudPass {
public:
	HudPass(const Mako::VulkanFunctions& functions, VkDevice device): m_vk(functions), m_device(device) {}
	~HudPass() { Destroy(); }

	bool Create();  // false: Destroy frees what was made
	void Destroy(); // the GPU is done with it

	struct Hudless { // as makoHudless.comp has it
		VkBuffer     guides = VK_NULL_HANDLE;
		GuideFrame   frame;             // of which it takes the picture without HUD
		bool         ten_bit = false;   // that picture's format, A2B10G10R10; else R8G8B8A8
		VkImageView  real    = VK_NULL_HANDLE; // SHADER_READ_ONLY_OPTIMAL
	};
	void Take(VkCommandBuffer command, const Hudless& from, VkImageView to, vk::Extent2D extent) const; // to: GENERAL
	struct Paste {
		VkImageView real    = VK_NULL_HANDLE; // SHADER_READ_ONLY_OPTIMAL
		VkImageView hudless = VK_NULL_HANDLE; // the same frame without its HUD, in GENERAL
		float       lo = 0, hi = 0;           // HudSettings::PasteLo, PasteHi
		bool        ten_bit = false;          // the generated picture is A2B10G10R10
	};
	void PutBack(VkCommandBuffer command, const Paste& from, VkImageView generated, vk::Extent2D extent) const; // generated: GENERAL

private:
	struct Program {
		VkShaderModule        module     = VK_NULL_HANDLE;
		VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
		VkPipelineLayout      layout     = VK_NULL_HANDLE;
		VkPipeline            pipeline   = VK_NULL_HANDLE;
	};
	using Binding = std::variant<VkDescriptorBufferInfo, VkDescriptorImageInfo>;
	bool Make(Program* program, std::span<const uint32_t> code, std::initializer_list<VkDescriptorType> types, uint32_t push_bytes);
	void Free(Program* program);
	void Run(VkCommandBuffer command, const Program& program, std::initializer_list<Binding> bindings, const void* constants, uint32_t bytes, vk::Extent2D extent) const;

	const Mako::VulkanFunctions& m_vk;
	const VkDevice               m_device;
	VkSampler                    m_sampler = VK_NULL_HANDLE;
	Program                      m_take, m_paste_sdr, m_paste_hdr;
};

} // namespace Picture::FrameGen::Lsfg
