#include "graphics/picture/framegen/mako/copyPass.h"

#include "graphics/picture/framegen/mako/shaders/makoCopy.spv.h"

#include <array>

namespace Picture::FrameGen::Mako {
namespace {

struct PushConstants {
	int32_t width, height, mode;
};

} // namespace

bool CopyPass::Create() {
	VkSamplerCreateInfo nearest {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	nearest.magFilter    = VK_FILTER_NEAREST;
	nearest.minFilter    = VK_FILTER_NEAREST;
	nearest.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	nearest.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	nearest.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (m_vk.vkCreateSampler(m_device, &nearest, nullptr, &m_sampler) != VK_SUCCESS) return false;
	VkShaderModuleCreateInfo code {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	code.codeSize = sizeof(kMakoCopySpv);
	code.pCode    = kMakoCopySpv;
	if (m_vk.vkCreateShaderModule(m_device, &code, nullptr, &m_module) != VK_SUCCESS) return false;
	std::array<VkDescriptorSetLayoutBinding, 2> bindings {};
	bindings[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	bindings[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo set {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	set.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set.bindingCount = static_cast<uint32_t>(bindings.size());
	set.pBindings    = bindings.data();
	if (m_vk.vkCreateDescriptorSetLayout(m_device, &set, nullptr, &m_set_layout) != VK_SUCCESS) return false;
	const VkPushConstantRange  push {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
	VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_set_layout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if (m_vk.vkCreatePipelineLayout(m_device, &layout, nullptr, &m_layout) != VK_SUCCESS) return false;
	VkComputePipelineCreateInfo pipeline {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
	pipeline.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = m_module;
	pipeline.stage.pName  = "main";
	pipeline.layout       = m_layout;
	return m_vk.vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &m_pipeline) == VK_SUCCESS;
}

void CopyPass::Destroy() {
	if (m_pipeline != VK_NULL_HANDLE) m_vk.vkDestroyPipeline(m_device, m_pipeline, nullptr);
	if (m_layout != VK_NULL_HANDLE) m_vk.vkDestroyPipelineLayout(m_device, m_layout, nullptr);
	if (m_set_layout != VK_NULL_HANDLE) m_vk.vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
	if (m_module != VK_NULL_HANDLE) m_vk.vkDestroyShaderModule(m_device, m_module, nullptr);
	if (m_sampler != VK_NULL_HANDLE) m_vk.vkDestroySampler(m_device, m_sampler, nullptr);
	m_pipeline   = VK_NULL_HANDLE;
	m_layout     = VK_NULL_HANDLE;
	m_set_layout = VK_NULL_HANDLE;
	m_module     = VK_NULL_HANDLE;
	m_sampler    = VK_NULL_HANDLE;
}

void CopyPass::In(VkCommandBuffer command, uint32_t family, VkImageView real, const SharedImage& input, vk::Extent2D extent, bool linear) const {
	FromProgram(command, family, input.image, VK_ACCESS_SHADER_WRITE_BIT);
	Copy(command, real, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, input.view, extent, linear ? Mode::ToEncoded : Mode::Plain);
	ToProgram(command, family, input.image, VK_ACCESS_SHADER_WRITE_BIT);
}

void CopyPass::Out(VkCommandBuffer command, uint32_t family, const SharedImage& output, VkImageView shown, vk::Extent2D extent, bool linear) const {
	FromProgram(command, family, output.image, VK_ACCESS_SHADER_READ_BIT);
	Copy(command, output.view, VK_IMAGE_LAYOUT_GENERAL, shown, extent, linear ? Mode::ToLinear : Mode::Plain);
	ToProgram(command, family, output.image, VK_ACCESS_SHADER_READ_BIT);
}

void CopyPass::FromProgram(VkCommandBuffer command, uint32_t family, VkImage image, VkAccessFlags access) const {
	VkImageMemoryBarrier own {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	own.srcAccessMask       = 0;
	own.dstAccessMask       = access;
	own.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
	own.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
	own.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	own.dstQueueFamilyIndex = family;
	own.image               = image;
	own.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	// (Also orders this copy after everything submitted before it: the program's last batch was waited for.)
	VkMemoryBarrier before {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	before.dstAccessMask = access;
	m_vk.vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 1, &own);
}

void CopyPass::ToProgram(VkCommandBuffer command, uint32_t family, VkImage image, VkAccessFlags access) const {
	VkImageMemoryBarrier give {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	give.srcAccessMask       = access;
	give.dstAccessMask       = 0;
	give.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
	give.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
	give.srcQueueFamilyIndex = family;
	give.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	give.image               = image;
	give.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	m_vk.vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &give);
}

void CopyPass::Copy(VkCommandBuffer command, VkImageView from, VkImageLayout layout, VkImageView to, vk::Extent2D extent, Mode mode) const {
	const VkDescriptorImageInfo         read {m_sampler, from, layout};
	const VkDescriptorImageInfo         write {VK_NULL_HANDLE, to, VK_IMAGE_LAYOUT_GENERAL};
	std::array<VkWriteDescriptorSet, 2> w {};
	for (uint32_t i = 0; i < 2; i++) {
		w[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w[i].dstBinding      = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType  = i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		w[i].pImageInfo      = i == 0 ? &read : &write;
	}
	m_vk.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
	m_vk.vkCmdPushDescriptorSetKHR(command, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 2, w.data());
	const PushConstants push {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), static_cast<int32_t>(mode)};
	m_vk.vkCmdPushConstants(command, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
	m_vk.vkCmdDispatch(command, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);
}

} // namespace Picture::FrameGen::Mako
