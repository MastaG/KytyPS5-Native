#include "graphics/presentation/link/picturePass.h"

#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_link_picture_spv.h"
#include "graphics/presentation/link/coder.h"

#include <array>

namespace Libs::Link {

using namespace Libs::Graphics;

namespace {

struct Push { // as in the shader
	uint32_t flags  = 0;
	uint32_t taps_x = 1, taps_y = 1;
	float    step_x = 0.0f, step_y = 0.0f;
	float    sdr_white = 0.0f;
	uint32_t tone      = 0;
};

} // namespace

PicturePass::PicturePass(GraphicContext& graphics, bool hdr, bool fine): m_graphics(graphics), m_hdr(hdr), m_fine(fine) {
	const auto            device = graphics.device;
	bool                  ok     = true; // (without memory for it the app goes, and the title stays)
	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	ok = ok && device.createSampler(&sampler, nullptr, &m_sampler) == vk::Result::eSuccess;
	const vk::DescriptorSetLayoutBinding binding {0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment};
	vk::DescriptorSetLayoutCreateInfo    set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = 1;
	set.pBindings    = &binding;
	ok = ok && device.createDescriptorSetLayout(&set, nullptr, &m_set) == vk::Result::eSuccess;
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eFragment, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_set;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	ok = ok && device.createPipelineLayout(&layout, nullptr, &m_layout) == vk::Result::eSuccess;
	if (!ok) {
		return;
	}
	const auto vertex   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, device);
	const auto fragment = CompileSPV(GPU_LINK_PICTURE_SPV, device);
	std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
	stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
	stages[0].module = vertex;
	stages[0].pName  = "main";
	stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
	stages[1].module = fragment;
	stages[1].pName  = "main";
	vk::PipelineVertexInputStateCreateInfo   vertex_input {};
	vk::PipelineInputAssemblyStateCreateInfo assembly {};
	assembly.topology = vk::PrimitiveTopology::eTriangleList;
	vk::PipelineViewportStateCreateInfo viewport {};
	viewport.viewportCount = 1;
	viewport.scissorCount  = 1;
	vk::PipelineRasterizationStateCreateInfo rasterization {};
	rasterization.lineWidth = 1.0f;
	vk::PipelineMultisampleStateCreateInfo multisample {};
	multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
	vk::PipelineColorBlendAttachmentState attachment {};
	attachment.blendEnable         = VK_TRUE; // (the title's picture itself is opaque)
	attachment.srcColorBlendFactor = vk::BlendFactor::eOne;
	attachment.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
	attachment.srcAlphaBlendFactor = vk::BlendFactor::eOne;
	attachment.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
	attachment.colorWriteMask      = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
	vk::PipelineColorBlendStateCreateInfo blend {};
	blend.attachmentCount = 1;
	blend.pAttachments    = &attachment;
	const std::array                   dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
	vk::PipelineDynamicStateCreateInfo dynamic {};
	dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
	dynamic.pDynamicStates    = dynamic_states.data();
	const vk::Format                format = Coder::Format(hdr, fine);
	vk::PipelineRenderingCreateInfo rendering {};
	rendering.colorAttachmentCount    = 1;
	rendering.pColorAttachmentFormats = &format;
	vk::GraphicsPipelineCreateInfo create {};
	create.pNext               = &rendering;
	create.stageCount          = static_cast<uint32_t>(stages.size());
	create.pStages             = stages.data();
	create.pVertexInputState   = &vertex_input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState      = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState   = &multisample;
	create.pColorBlendState    = &blend;
	create.pDynamicState       = &dynamic;
	create.layout              = m_layout;
	if (device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &m_pipeline) != vk::Result::eSuccess) {
		m_pipeline = nullptr;
	}
	device.destroyShaderModule(fragment, nullptr);
	device.destroyShaderModule(vertex, nullptr);
}

PicturePass::~PicturePass() {
	const auto device = m_graphics.device;
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_set, nullptr);
	device.destroySampler(m_sampler, nullptr);
}

void PicturePass::Draw(vk::CommandBuffer command, const Source* source, vk::ImageView target, Size whole, Size shown, bool first) {
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView   = target;
	attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
	attachment.loadOp      = first ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
	attachment.storeOp     = vk::AttachmentStoreOp::eStore;
	attachment.clearValue.color.float32[3] = 1.0f; // black
	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = vk::Extent2D {whole.width, whole.height};
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	if (source != nullptr) {
		const vk::DescriptorImageInfo image {m_sampler, source->view, vk::ImageLayout::eShaderReadOnlyOptimal};
		vk::WriteDescriptorSet        write {};
		write.descriptorCount = 1;
		write.descriptorType  = vk::DescriptorType::eCombinedImageSampler;
		write.pImageInfo      = &image;
		command.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, m_layout, 0, 1, &write);
		const Push push {.flags  = source->flags | (m_hdr ? 2u : 0u), // (KYTY_HDR_TO_SDR is for the TV)
		                 .taps_x = Taps(source->size.width, shown.width),
		                 .taps_y = Taps(source->size.height, shown.height),
		                 .step_x = 1.0f / static_cast<float>(shown.width),
		                 .step_y = 1.0f / static_cast<float>(shown.height),
		                 .sdr_white = static_cast<float>(source->look.white_nits),
		                 .tone      = static_cast<uint32_t>(source->look.tone)};
		command.pushConstants(m_layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(push), &push);
		command.bindPipeline(vk::PipelineBindPoint::eGraphics, m_pipeline);
		const vk::Viewport viewport {0.0f, 0.0f, static_cast<float>(shown.width), static_cast<float>(shown.height), 0.0f, 1.0f};
		const vk::Rect2D   scissor {{0, 0}, {shown.width, shown.height}};
		command.setViewport(0, 1, &viewport);
		command.setScissor(0, 1, &scissor);
		command.draw(3, 1, 0, 0);
	}
	command.endRendering();
}

} // namespace Libs::Link
