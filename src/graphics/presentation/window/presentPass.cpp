#include "graphics/presentation/window/presentPass.h"

#include "gpu_blit_shaders/gpu_video_out_present_spv.h"
#include "graphics/presentation/window/windowInternal.h"

#include <array>

namespace Libs::Graphics {
namespace {

struct Push {
	uint32_t flags;
	int32_t  left, top, width, height;
	int32_t  panel_left, panel_top, panel_width, panel_height;
};

} // namespace

PresentPass::~PresentPass() {
	auto device = m_graphics.device;
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_descriptors, nullptr);
	device.destroySampler(m_sampler, nullptr);
}

void PresentPass::Make() {
	auto                  device = m_graphics.device;
	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_sampler), "create the present pass's sampler");
	const std::array<vk::DescriptorSetLayoutBinding, 3> bindings {{{0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute},
	                                                               {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute},
	                                                               {2, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute}}};
	vk::DescriptorSetLayoutCreateInfo set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = static_cast<uint32_t>(bindings.size());
	set.pBindings    = bindings.data();
	RequireVulkanSuccess(device.createDescriptorSetLayout(&set, nullptr, &m_descriptors), "create the present pass's descriptors");
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_descriptors;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_layout), "create the present pass's layout");
	const auto                    module = CompileSPV(GPU_VIDEO_OUT_PRESENT_SPV, device);
	vk::ComputePipelineCreateInfo create {};
	create.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	create.stage.module = module;
	create.stage.pName  = "main";
	create.layout       = m_layout;
	RequireVulkanSuccess(device.createComputePipelines(nullptr, 1, &create, nullptr, &m_pipeline), "create the present pass");
	device.destroyShaderModule(module, nullptr);
}

void PresentPass::Record(vk::CommandBuffer command, vk::ImageView from, vk::Image image, vk::ImageView to, vk::Extent2D size, const vk::Rect2D& rect,
                         uint32_t flags, const std::optional<OverlayPanel::Shown>& panel, const MarkPass* marks, const Fkat::Fills* fills) {
	if (m_pipeline == nullptr) Make();
	const auto turn = [&](vk::PipelineStageFlagBits2 before, vk::AccessFlags2 wrote, vk::PipelineStageFlagBits2 after, vk::AccessFlags2 does, vk::ImageLayout old,
	                      vk::ImageLayout now) {
		vk::ImageMemoryBarrier2 barrier {};
		barrier.srcStageMask        = before;
		barrier.srcAccessMask       = wrote;
		barrier.dstStageMask        = after;
		barrier.dstAccessMask       = does;
		barrier.oldLayout           = old;
		barrier.newLayout           = now;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image               = image;
		barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk::DependencyInfo dependency {};
		dependency.imageMemoryBarrierCount = 1;
		dependency.pImageMemoryBarriers    = &barrier;
		command.pipelineBarrier2(dependency);
	};
	using Stage = vk::PipelineStageFlagBits2;
	using Access = vk::AccessFlagBits2;
	turn(Stage::eTransfer, {}, Stage::eComputeShader, Access::eShaderStorageWrite, vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral);
	const vk::DescriptorImageInfo               read {m_sampler, from, vk::ImageLayout::eShaderReadOnlyOptimal}, write {nullptr, to, vk::ImageLayout::eGeneral};
	const vk::DescriptorImageInfo         over {m_sampler, panel ? panel->view : from, vk::ImageLayout::eShaderReadOnlyOptimal}; // (none: nobody reads it)
	std::array<vk::WriteDescriptorSet, 3>       sets {};
	sets[0].dstBinding      = 0;
	sets[0].descriptorCount = 1;
	sets[0].descriptorType  = vk::DescriptorType::eCombinedImageSampler;
	sets[0].pImageInfo      = &read;
	sets[1].dstBinding      = 1;
	sets[1].descriptorCount = 1;
	sets[1].descriptorType  = vk::DescriptorType::eStorageImage;
	sets[1].pImageInfo      = &write;
	sets[2]                 = sets[0];
	sets[2].dstBinding      = 2;
	sets[2].pImageInfo      = &over;
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_layout, 0, static_cast<uint32_t>(sets.size()), sets.data());
	const vk::Rect2D lies = panel ? panel->rect : vk::Rect2D {};
	const Push push {flags, rect.offset.x, rect.offset.y, static_cast<int32_t>(rect.extent.width), static_cast<int32_t>(rect.extent.height),
	                 lies.offset.x, lies.offset.y, static_cast<int32_t>(lies.extent.width), static_cast<int32_t>(lies.extent.height)};
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
	command.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
	if (marks != nullptr && fills != nullptr) {
		turn(Stage::eComputeShader, Access::eShaderStorageWrite, Stage::eComputeShader, Access::eShaderStorageWrite, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
		marks->Record(command, to, *fills);
	}
	turn(Stage::eComputeShader, Access::eShaderStorageWrite, Stage::eAllCommands, Access::eMemoryRead, vk::ImageLayout::eGeneral, vk::ImageLayout::ePresentSrcKHR);
}

} // namespace Libs::Graphics
