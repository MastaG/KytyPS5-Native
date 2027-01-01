// The copy between the presenter's pictures and the shared images (makoCopy.comp). The shared images have no transfer usage (the
// program's rule), so a compute pass does both ways. Each passes to the program and back through VK_QUEUE_FAMILY_EXTERNAL.
#pragma once
#include "graphics/picture/framegen/mako/sharedImage.h"
#include "graphics/picture/framegen/mako/vulkanFunctions.h"

namespace Picture::FrameGen::Mako {

class CopyPass {
public:
	CopyPass(const VulkanFunctions& functions, VkDevice device): m_vk(functions), m_device(device) {}
	~CopyPass() { Destroy(); }

	bool Create();  // false: Destroy frees what was made
	void Destroy(); // the GPU is done with it

	// `family`: of the queue that will run `command` (it can change from one picture to the next: CommandScheduler::RecordingFamily).
	// `linear`: the presenter's picture holds linear SDR values, the shared one sRGB-encoded ones. Both pictures are `extent` in size.
	void In(VkCommandBuffer command, uint32_t family, VkImageView real, const SharedImage& input, vk::Extent2D extent, bool linear) const;   // real: SHADER_READ_ONLY_OPTIMAL
	void Out(VkCommandBuffer command, uint32_t family, const SharedImage& output, VkImageView shown, vk::Extent2D extent, bool linear) const; // shown: GENERAL

	// A shared image from the other device, and back to it. `access`: of the compute passes between the two; the first also orders them after all before it.
	void FromProgram(VkCommandBuffer command, uint32_t family, VkImage image, VkAccessFlags access) const;
	void ToProgram(VkCommandBuffer command, uint32_t family, VkImage image, VkAccessFlags access) const;

private:
	enum class Mode : int32_t { Plain = 0, ToEncoded = 1, ToLinear = 2 }; // makoCopy.comp

	void Copy(VkCommandBuffer command, VkImageView from, VkImageLayout layout, VkImageView to, vk::Extent2D extent, Mode mode) const;

	const VulkanFunctions& m_vk;
	const VkDevice         m_device;
	VkSampler              m_sampler    = VK_NULL_HANDLE;
	VkShaderModule         m_module     = VK_NULL_HANDLE;
	VkDescriptorSetLayout  m_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout       m_layout     = VK_NULL_HANDLE;
	VkPipeline             m_pipeline   = VK_NULL_HANDLE;
};

} // namespace Picture::FrameGen::Mako
