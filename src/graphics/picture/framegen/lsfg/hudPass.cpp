#include "graphics/picture/framegen/lsfg/hudPass.h"

#include "graphics/picture/framegen/mako/shaders/makoHudPasteHdr.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudPasteSdr.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudless.spv.h"

#include <array>

namespace Picture::FrameGen::Lsfg {
namespace {

constexpr uint32_t kMostBindings = 3;

struct TakeConstants { // makoHudless.comp
	int32_t  width, height, hudless_width, hudless_height;
	uint32_t offset, pitch; // in 4-byte words
	uint32_t ten_bit;
};
struct PasteConstants { // makoHudPaste.comp
	int32_t width, height;
	float   lo, hi;
};

} // namespace

bool HudPass::Create() {
	VkSamplerCreateInfo nearest {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	nearest.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	nearest.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	nearest.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (m_vk.vkCreateSampler(m_device, &nearest, nullptr, &m_sampler) != VK_SUCCESS) return false;
	constexpr auto kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kStored = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	return Make(&m_take, kMakoHudlessSpv, {kBuffer, kStored, kSampled}, sizeof(TakeConstants)) &&
	       Make(&m_paste_sdr, kMakoHudPasteSdrSpv, {kStored, kSampled, kSampled}, sizeof(PasteConstants)) &&
	       Make(&m_paste_hdr, kMakoHudPasteHdrSpv, {kStored, kSampled, kSampled}, sizeof(PasteConstants));
}

bool HudPass::Make(Program* program, std::span<const uint32_t> code, std::initializer_list<VkDescriptorType> types, uint32_t push_bytes) {
	VkShaderModuleCreateInfo module {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	module.codeSize = code.size_bytes();
	module.pCode    = code.data();
	if (m_vk.vkCreateShaderModule(m_device, &module, nullptr, &program->module) != VK_SUCCESS) return false;
	std::array<VkDescriptorSetLayoutBinding, kMostBindings> bindings {};
	uint32_t                                                count = 0;
	for (const auto type: types) {
		bindings[count] = {count, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
		count++;
	}
	VkDescriptorSetLayoutCreateInfo set {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	set.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set.bindingCount = count;
	set.pBindings    = bindings.data();
	if (m_vk.vkCreateDescriptorSetLayout(m_device, &set, nullptr, &program->set_layout) != VK_SUCCESS) return false;
	const VkPushConstantRange  push {VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
	VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &program->set_layout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if (m_vk.vkCreatePipelineLayout(m_device, &layout, nullptr, &program->layout) != VK_SUCCESS) return false;
	VkComputePipelineCreateInfo pipeline {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
	pipeline.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = program->module;
	pipeline.stage.pName  = "main";
	pipeline.layout       = program->layout;
	return m_vk.vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &program->pipeline) == VK_SUCCESS;
}

void HudPass::Free(Program* program) {
	if (program->pipeline != VK_NULL_HANDLE) m_vk.vkDestroyPipeline(m_device, program->pipeline, nullptr);
	if (program->layout != VK_NULL_HANDLE) m_vk.vkDestroyPipelineLayout(m_device, program->layout, nullptr);
	if (program->set_layout != VK_NULL_HANDLE) m_vk.vkDestroyDescriptorSetLayout(m_device, program->set_layout, nullptr);
	if (program->module != VK_NULL_HANDLE) m_vk.vkDestroyShaderModule(m_device, program->module, nullptr);
	*program = {};
}

void HudPass::Destroy() {
	for (auto* p: {&m_take, &m_paste_sdr, &m_paste_hdr}) Free(p);
	if (m_sampler != VK_NULL_HANDLE) m_vk.vkDestroySampler(m_device, m_sampler, nullptr);
	m_sampler = VK_NULL_HANDLE;
}

void HudPass::Take(VkCommandBuffer command, const Hudless& from, VkImageView to, vk::Extent2D extent) const {
	const auto&         plane = from.frame.hudless;
	const TakeConstants constants {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), static_cast<int32_t>(plane.width),
	                               static_cast<int32_t>(plane.height), static_cast<uint32_t>(plane.offset / 4), plane.pitch, from.ten_bit ? 1u : 0u};
	Run(command, m_take,
	    {VkDescriptorBufferInfo {from.guides, 0, VK_WHOLE_SIZE}, VkDescriptorImageInfo {VK_NULL_HANDLE, to, VK_IMAGE_LAYOUT_GENERAL},
	     VkDescriptorImageInfo {m_sampler, from.real, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
	    &constants, sizeof(constants), extent);
}

void HudPass::PutBack(VkCommandBuffer command, const Paste& from, VkImageView generated, vk::Extent2D extent) const {
	const PasteConstants constants {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), from.lo, from.hi};
	Run(command, from.ten_bit ? m_paste_hdr : m_paste_sdr,
	    {VkDescriptorImageInfo {VK_NULL_HANDLE, generated, VK_IMAGE_LAYOUT_GENERAL},
	     VkDescriptorImageInfo {m_sampler, from.real, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	     VkDescriptorImageInfo {m_sampler, from.hudless, VK_IMAGE_LAYOUT_GENERAL}},
	    &constants, sizeof(constants), extent);
}

void HudPass::Run(VkCommandBuffer command, const Program& program, std::initializer_list<Binding> bindings, const void* constants, uint32_t bytes,
                  vk::Extent2D extent) const {
	std::array<VkWriteDescriptorSet, kMostBindings> writes {};
	uint32_t                                        count = 0;
	for (const auto& b: bindings) {
		auto& w           = writes[count];
		w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstBinding      = count++;
		w.descriptorCount = 1;
		if (const auto* buffer = std::get_if<VkDescriptorBufferInfo>(&b)) {
			w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			w.pBufferInfo    = buffer;
		} else {
			w.pImageInfo     = std::get_if<VkDescriptorImageInfo>(&b);
			w.descriptorType = w.pImageInfo->sampler != VK_NULL_HANDLE ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		}
	}
	m_vk.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, program.pipeline);
	m_vk.vkCmdPushDescriptorSetKHR(command, VK_PIPELINE_BIND_POINT_COMPUTE, program.layout, 0, count, writes.data());
	m_vk.vkCmdPushConstants(command, program.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, bytes, constants);
	m_vk.vkCmdDispatch(command, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);
}

} // namespace Picture::FrameGen::Lsfg
