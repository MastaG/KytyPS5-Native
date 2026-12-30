#include "graphics/presentation/link/pictureCompute.h"

#include "gpu_blit_shaders/gpu_link_pass_spv.h"

#include <array>

namespace Libs::Link {

using namespace Libs::Graphics;

namespace {

struct Push { // as in the shader
	PictureValues values;
	int32_t       width = 0, height = 0;
};

} // namespace

PictureCompute::PictureCompute(GraphicContext& graphics): m_graphics(graphics) {
	const auto            device = graphics.device;
	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	const std::array bindings {vk::DescriptorSetLayoutBinding {0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute},
	                           vk::DescriptorSetLayoutBinding {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute}};
	vk::DescriptorSetLayoutCreateInfo set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = static_cast<uint32_t>(bindings.size());
	set.pBindings    = bindings.data();
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_set;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if (device.createSampler(&sampler, nullptr, &m_sampler) != vk::Result::eSuccess || device.createDescriptorSetLayout(&set, nullptr, &m_set) != vk::Result::eSuccess ||
	    device.createPipelineLayout(&layout, nullptr, &m_layout) != vk::Result::eSuccess) {
		return; // (what there is goes with this)
	}
	const auto                    module = CompileSPV(GPU_LINK_PASS_SPV, device);
	vk::ComputePipelineCreateInfo create {};
	create.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	create.stage.module = module;
	create.stage.pName  = "main";
	create.layout       = m_layout;
	if (device.createComputePipelines(nullptr, 1, &create, nullptr, &m_pipeline) != vk::Result::eSuccess) {
		m_pipeline = nullptr;
	}
	device.destroyShaderModule(module, nullptr);
}

PictureCompute::~PictureCompute() {
	const auto device = m_graphics.device;
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_set, nullptr);
	device.destroySampler(m_sampler, nullptr);
}

void PictureCompute::Record(vk::CommandBuffer command, const PictureToMake& source, vk::ImageView target, Size whole, Size shown, bool hdr) const {
	const vk::DescriptorImageInfo         from {m_sampler, source.view, vk::ImageLayout::eShaderReadOnlyOptimal}, to {nullptr, target, vk::ImageLayout::eGeneral};
	std::array<vk::WriteDescriptorSet, 2> sets {};
	sets[0].descriptorCount = 1;
	sets[0].descriptorType  = vk::DescriptorType::eCombinedImageSampler;
	sets[0].pImageInfo      = &from;
	sets[1].dstBinding      = 1;
	sets[1].descriptorCount = 1;
	sets[1].descriptorType  = vk::DescriptorType::eStorageImage;
	sets[1].pImageInfo      = &to;
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_layout, 0, static_cast<uint32_t>(sets.size()), sets.data());
	const Push push {.values = ValuesOf(source, hdr, shown), .width = static_cast<int32_t>(shown.width), .height = static_cast<int32_t>(shown.height)};
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
	command.dispatch((whole.width + 7) / 8, (whole.height + 7) / 8, 1);
}

} // namespace Libs::Link
