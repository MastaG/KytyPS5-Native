#include "graphics/presentation/window/markPass.h"

#include "gpu_blit_shaders/gpu_fkat_fill_spv.h"
#include "graphics/picture/control/cadenceSwitches.h"

#include <array>

namespace Libs::Graphics {
namespace {

struct Push { // as in the shader
	int32_t              left, top, width, height;
	std::array<float, 4> colour;
};

} // namespace

bool MarkPass::Wanted() {
	return Fkat::On() && Picture::Control::FkatByPass();
}

bool MarkPass::Takes(const GraphicContext& graphics, vk::Format format) {
	return graphics.WritesWithoutFormat(format);
}

MarkPass::MarkPass(GraphicContext& graphics): m_graphics(graphics) {
	auto                                 device = graphics.device;
	const vk::DescriptorSetLayoutBinding binding {0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute};
	vk::DescriptorSetLayoutCreateInfo    set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = 1;
	set.pBindings    = &binding;
	RequireVulkanSuccess(device.createDescriptorSetLayout(&set, nullptr, &m_descriptors), "create the marks' descriptors");
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_descriptors;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_layout), "create the marks' layout");
	const auto                    module = CompileSPV(GPU_FKAT_FILL_SPV, device);
	vk::ComputePipelineCreateInfo create {};
	create.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	create.stage.module = module;
	create.stage.pName  = "main";
	create.layout       = m_layout;
	RequireVulkanSuccess(device.createComputePipelines(nullptr, 1, &create, nullptr, &m_pipeline), "create the marks' pass");
	device.destroyShaderModule(module, nullptr);
}

MarkPass::~MarkPass() {
	auto device = m_graphics.device;
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_descriptors, nullptr);
}

void MarkPass::Record(vk::CommandBuffer command, vk::ImageView image, const Fkat::Fills& fills) const {
	if (fills.step_count == 0) return;
	const vk::DescriptorImageInfo target {nullptr, image, vk::ImageLayout::eGeneral};
	vk::WriteDescriptorSet        write {};
	write.descriptorCount = 1;
	write.descriptorType  = vk::DescriptorType::eStorageImage;
	write.pImageInfo      = &target;
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_layout, 0, 1, &write);
	for (uint32_t s = 0; s < fills.step_count; s++) {
		if (s != 0) { // (over the step before it)
			vk::MemoryBarrier2 over {};
			over.srcStageMask  = vk::PipelineStageFlagBits2::eComputeShader;
			over.srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
			over.dstStageMask  = vk::PipelineStageFlagBits2::eComputeShader;
			over.dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
			vk::DependencyInfo dependency {};
			dependency.memoryBarrierCount = 1;
			dependency.pMemoryBarriers    = &over;
			command.pipelineBarrier2(dependency);
		}
		const auto& step = fills.steps[s];
		for (const auto& rect: fills.Of(step)) {
			const Push push {rect.offset.x, rect.offset.y, static_cast<int32_t>(rect.extent.width), static_cast<int32_t>(rect.extent.height), step.colour};
			command.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
			command.dispatch((rect.extent.width + 7) / 8, (rect.extent.height + 7) / 8, 1);
		}
	}
}

} // namespace Libs::Graphics
