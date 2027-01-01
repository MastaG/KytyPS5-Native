#include "graphics/picture/framegen/fsr3/scaler.h"

#include "graphics/picture/framegen/fgScale.spv.h"

#include <array>

namespace Picture::FrameGen::Fsr3 {
namespace {

using L = vk::ImageLayout;

constexpr uint32_t kGroup = 8; // fgScale.comp

struct Numbers {
	int32_t width, height;
};

} // namespace

bool Scaler::Make() {
	vk::SamplerCreateInfo linear {};
	linear.magFilter = linear.minFilter = vk::Filter::eLinear;
	linear.addressModeU = linear.addressModeV = linear.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	const auto new_sampler = g.device.createSampler(linear);
	if (new_sampler.result != vk::Result::eSuccess) return false;
	sampler = new_sampler.value;
	linear.magFilter = linear.minFilter = vk::Filter::eNearest;
	const auto other = g.device.createSampler(linear);
	if (other.result != vk::Result::eSuccess) return false;
	nearest = other.value;

	const std::array<vk::DescriptorSetLayoutBinding, 2> bindings {
	    {{0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr}, {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr}}};
	vk::DescriptorSetLayoutCreateInfo set {};
	set.flags          = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount   = static_cast<uint32_t>(bindings.size());
	set.pBindings      = bindings.data();
	const auto new_set = g.device.createDescriptorSetLayout(set);
	if (new_set.result != vk::Result::eSuccess) return false;
	set_layout = new_set.value;

	const vk::PushConstantRange  numbers {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Numbers)};
	vk::PipelineLayoutCreateInfo whole {};
	whole.setLayoutCount         = 1;
	whole.pSetLayouts            = &set_layout;
	whole.pushConstantRangeCount = 1;
	whole.pPushConstantRanges    = &numbers;
	const auto new_layout        = g.device.createPipelineLayout(whole);
	if (new_layout.result != vk::Result::eSuccess) return false;
	layout = new_layout.value;

	vk::ShaderModuleCreateInfo code {};
	code.codeSize         = sizeof(kFgScaleSpv);
	code.pCode            = kFgScaleSpv;
	const auto new_module = g.device.createShaderModule(code);
	if (new_module.result != vk::Result::eSuccess) return false;
	vk::ComputePipelineCreateInfo info {};
	info.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	info.stage.module = new_module.value;
	info.stage.pName  = "main";
	info.layout       = layout;
	const bool made   = g.device.createComputePipelines(nullptr, 1, &info, nullptr, &pipeline) == vk::Result::eSuccess;
	g.device.destroyShaderModule(new_module.value);
	return made;
}

vk::ImageView Scaler::See(vk::Image image, vk::Format format, vk::ImageUsageFlags usage) {
	vk::ImageViewUsageCreateInfo only {};
	only.usage = usage;
	vk::ImageViewCreateInfo info {};
	info.pNext            = &only;
	info.image            = image;
	info.viewType         = vk::ImageViewType::e2D;
	info.format           = format;
	info.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	const auto made       = g.device.createImageView(info);
	if (made.result != vk::Result::eSuccess) return {};
	views.push_back({made.value});
	return made.value;
}

void Scaler::Scale(vk::CommandBuffer command, vk::Image from, vk::Extent2D from_size, vk::Image to, vk::Extent2D to_size, vk::Format format,
                   vk::Filter filter) {
	if (queues == Queues::Graphics) return Blit(command, from, from_size, to, to_size, filter);
	if (health.Failed()) return;
	if (!pipeline && !Make()) return health.Fail("the pass that scales a picture could not be made");
	const vk::ImageView source = See(from, format, vk::ImageUsageFlagBits::eSampled), target = See(to, format, vk::ImageUsageFlagBits::eStorage);
	if (!source || !target) return health.Fail("no view of a picture to scale");

	Barrier(command, from, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, kCopyRead, kShaderRead);
	Barrier(command, to, L::eTransferDstOptimal, L::eGeneral, kCopyWrite, kShaderWrite);
	const vk::DescriptorImageInfo         read {filter == vk::Filter::eNearest ? nearest : sampler, source, L::eShaderReadOnlyOptimal}, written {nullptr, target, L::eGeneral};
	std::array<vk::WriteDescriptorSet, 2> writes {};
	writes[0].dstBinding     = 0;
	writes[0].descriptorType = vk::DescriptorType::eCombinedImageSampler;
	writes[0].pImageInfo     = &read;
	writes[1].dstBinding     = 1;
	writes[1].descriptorType = vk::DescriptorType::eStorageImage;
	writes[1].pImageInfo     = &written;
	for (auto& w: writes) w.descriptorCount = 1;
	const Numbers numbers {static_cast<int32_t>(to_size.width), static_cast<int32_t>(to_size.height)};
	command.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, static_cast<uint32_t>(writes.size()), writes.data());
	command.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(numbers), &numbers);
	command.dispatch((to_size.width + kGroup - 1) / kGroup, (to_size.height + kGroup - 1) / kGroup, 1);
	Barrier(command, from, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, kShaderRead, kCopyRead);
	Barrier(command, to, L::eGeneral, L::eTransferDstOptimal, kShaderWrite, kCopyWrite);
}

void Scaler::Submitted(uint64_t tick) {
	for (auto& v: views) {
		if (v.tick == 0) v.tick = tick;
	}
	while (!views.empty() && passed(views.front().tick)) {
		g.device.destroyImageView(views.front().view);
		views.pop_front();
	}
}

void Scaler::Free() {
	for (auto& v: views) g.device.destroyImageView(v.view);
	views.clear();
	if (pipeline) g.device.destroyPipeline(pipeline);
	if (layout) g.device.destroyPipelineLayout(layout);
	if (set_layout) g.device.destroyDescriptorSetLayout(set_layout);
	if (sampler) g.device.destroySampler(sampler);
	if (nearest) g.device.destroySampler(nearest);
	pipeline   = nullptr;
	layout     = nullptr;
	set_layout = nullptr;
	sampler    = nullptr;
	nearest    = nullptr;
}

} // namespace Picture::FrameGen::Fsr3
