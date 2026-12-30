#include "graphics/picture/framegen/fsr3/motionCheck.h"

#include "graphics/picture/framegen/fsr3/fgMvCheck.spv.h"

#include <array>

namespace Picture::FrameGen::Fsr3 {
namespace {

using L = vk::ImageLayout;

// The shader's bindings: 0 to 4 and 7 sampled (this frame, the one before, motion, mask, depth, offsets), 5, 6 and 8 written (motion, mask,
// offsets).
constexpr uint32_t   kBindings = 9;
vk::DescriptorType BindingType(uint32_t binding) {
	return binding < 5 || binding == 7 ? vk::DescriptorType::eCombinedImageSampler : vk::DescriptorType::eStorageImage;
}

} // namespace

bool MotionCheck::Make(vk::Format format, const OwnedImage& motion, const OwnedImage& depth) {
	made = MakeImages(format, motion, depth) && MakePipeline() && MakeSets();
	return made;
}

bool MotionCheck::MakeImages(vk::Format format, const OwnedImage& motion, const OwnedImage& depth) {
	const vk::Extent2D size    = depth.Extent();
	const auto         copied  = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst | (queues == Queues::Any ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlags {});
	const auto         written = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	if (!MakeImage(g, small[0], format, size, copied, queues) || !MakeImage(g, small[1], format, size, copied, queues) ||
	    !MakeImage(g, mask, vk::Format::eR8Unorm, size, written, queues) || !MakeImage(g, offsets, vk::Format::eR16G16Sfloat, size, written, queues)) {
		return false;
	}
	small_view[0] = MakeView(g, small[0]);
	small_view[1] = MakeView(g, small[1]);
	mask_view     = MakeView(g, mask);
	motion_view   = MakeView(g, motion);
	depth_view    = MakeView(g, depth);
	offsets_view  = MakeView(g, offsets);
	return small_view[0] && small_view[1] && mask_view && motion_view && depth_view && offsets_view;
}

bool MotionCheck::MakePipeline() {
	vk::SamplerCreateInfo si {};
	si.magFilter    = vk::Filter::eNearest;
	si.minFilter    = vk::Filter::eNearest;
	si.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	si.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	si.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	const auto new_sampler = g.device.createSampler(si);
	if (new_sampler.result != vk::Result::eSuccess) return false;
	sampler = new_sampler.value;

	vk::ShaderModuleCreateInfo mi {};
	mi.codeSize           = sizeof(kFgMvCheckSpv);
	mi.pCode              = kFgMvCheckSpv;
	const auto new_module = g.device.createShaderModule(mi);
	if (new_module.result != vk::Result::eSuccess) return false;
	module = new_module.value;

	std::array<vk::DescriptorSetLayoutBinding, kBindings> bindings {};
	for (uint32_t i = 0; i < kBindings; i++) {
		bindings[i].binding         = i;
		bindings[i].descriptorType  = BindingType(i);
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags      = vk::ShaderStageFlagBits::eCompute;
	}
	vk::DescriptorSetLayoutCreateInfo li {};
	li.bindingCount           = kBindings;
	li.pBindings              = bindings.data();
	const auto new_set_layout = g.device.createDescriptorSetLayout(li);
	if (new_set_layout.result != vk::Result::eSuccess) return false;
	set_layout = new_set_layout.value;

	vk::PushConstantRange pr {};
	pr.stageFlags = vk::ShaderStageFlagBits::eCompute;
	pr.size       = sizeof(CheckNumbers);
	vk::PipelineLayoutCreateInfo pli {};
	pli.setLayoutCount         = 1;
	pli.pSetLayouts            = &set_layout;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges    = &pr;
	const auto new_layout      = g.device.createPipelineLayout(pli);
	if (new_layout.result != vk::Result::eSuccess) return false;
	layout = new_layout.value;

	vk::ComputePipelineCreateInfo ci {};
	ci.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	ci.stage.module = module;
	ci.stage.pName  = "main";
	ci.layout       = layout;
	return g.device.createComputePipelines(nullptr, 1, &ci, nullptr, &pipeline) == vk::Result::eSuccess;
}

bool MotionCheck::MakeSets() {
	const std::array<vk::DescriptorPoolSize, 2> sizes {vk::DescriptorPoolSize {vk::DescriptorType::eCombinedImageSampler, 12},
	                                                   vk::DescriptorPoolSize {vk::DescriptorType::eStorageImage, 6}};
	vk::DescriptorPoolCreateInfo pi {};
	pi.maxSets          = 2;
	pi.poolSizeCount    = static_cast<uint32_t>(sizes.size());
	pi.pPoolSizes       = sizes.data();
	const auto new_pool = g.device.createDescriptorPool(pi);
	if (new_pool.result != vk::Result::eSuccess) return false;
	pool = new_pool.value;

	const std::array<vk::DescriptorSetLayout, 2> layouts {set_layout, set_layout};
	vk::DescriptorSetAllocateInfo ai {};
	ai.descriptorPool     = pool;
	ai.descriptorSetCount = 2;
	ai.pSetLayouts        = layouts.data();
	if (g.device.allocateDescriptorSets(&ai, sets) != vk::Result::eSuccess) return false;

	for (int k = 0; k < 2; k++) {
		const std::array<vk::DescriptorImageInfo, kBindings> images {
		    vk::DescriptorImageInfo {sampler, small_view[k], L::eShaderReadOnlyOptimal},
		    vk::DescriptorImageInfo {sampler, small_view[1 - k], L::eShaderReadOnlyOptimal},
		    vk::DescriptorImageInfo {sampler, motion_view, L::eGeneral},
		    vk::DescriptorImageInfo {sampler, mask_view, L::eGeneral},
		    vk::DescriptorImageInfo {sampler, depth_view, L::eShaderReadOnlyOptimal},
		    vk::DescriptorImageInfo {nullptr, motion_view, L::eGeneral},
		    vk::DescriptorImageInfo {nullptr, mask_view, L::eGeneral},
		    vk::DescriptorImageInfo {sampler, offsets_view, L::eGeneral},
		    vk::DescriptorImageInfo {nullptr, offsets_view, L::eGeneral}};
		std::array<vk::WriteDescriptorSet, kBindings> writes {};
		for (uint32_t i = 0; i < kBindings; i++) {
			writes[i].dstSet          = sets[k];
			writes[i].dstBinding      = i;
			writes[i].descriptorCount = 1;
			writes[i].descriptorType  = BindingType(i);
			writes[i].pImageInfo      = &images[i];
		}
		g.device.updateDescriptorSets(kBindings, writes.data(), 0, nullptr);
	}
	return true;
}

void MotionCheck::Free() {
	auto& d = g.device;
	for (auto* v: {&small_view[0], &small_view[1], &mask_view, &motion_view, &depth_view, &offsets_view}) {
		if (*v) d.destroyImageView(*v);
		*v = nullptr;
	}
	if (pool) d.destroyDescriptorPool(pool);
	if (pipeline) d.destroyPipeline(pipeline);
	if (layout) d.destroyPipelineLayout(layout);
	if (set_layout) d.destroyDescriptorSetLayout(set_layout);
	if (module) d.destroyShaderModule(module);
	if (sampler) d.destroySampler(sampler);
	pool       = nullptr;
	sets[0]    = nullptr;
	sets[1]    = nullptr;
	pipeline   = nullptr;
	layout     = nullptr;
	set_layout = nullptr;
	module     = nullptr;
	sampler    = nullptr;
	for (auto* i: {&small[0], &small[1], &mask, &offsets}) FreeImage(g, *i);
	pair.Forget();
	made = false;
}

// The frame at the guides' size, into this turn's image.
void MotionCheck::CopyFrame(vk::CommandBuffer command, const Target& frame, vk::Extent2D size, const OwnedImage& flow_color, Scaler& scaler) {
	const vk::Image    to   = small[pair.Current()].Get();
	const vk::Extent2D flow = flow_color.Extent();
	Barrier(command, to, L::eUndefined, L::eTransferDstOptimal, kShaderRead, kCopyWrite);
	if (from_flow_copy && flow.width >= size.width && flow.height >= size.height) {
		const Use copied_or_read {vk::PipelineStageFlagBits2::eTransfer | vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eTransferWrite};
		Barrier(command, flow_color.Get(), L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, copied_or_read, kCopyRead);
		scaler.Scale(command, flow_color.Get(), flow, to, size, frame.format);
		Barrier(command, flow_color.Get(), L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, kCopyRead, kShaderRead);
	} else {
		scaler.Scale(command, frame.image, frame.extent, to, size, frame.format);
	}
	Barrier(command, to, L::eTransferDstOptimal, L::eShaderReadOnlyOptimal, kCopyWrite, kShaderRead);
}

void MotionCheck::Record(vk::CommandBuffer command, const Target& frame, const Guides& guides, const OwnedImage& motion, const OwnedImage& flow_color, Scaler& scaler) {
	if (!made) return;
	CheckNumbers numbers {};
	numbers.mv_scale[0] = guides.mv_scale[0];
	numbers.mv_scale[1] = guides.mv_scale[1];
	numbers.size[0]     = static_cast<int32_t>(guides.depth.width);
	numbers.size[1]     = static_cast<int32_t>(guides.depth.height);
	numbers.prev_valid  = pair.Follows(guides.seq) ? 1 : 0;

	CopyFrame(command, frame, {guides.depth.width, guides.depth.height}, flow_color, scaler);
	Barrier(command, motion.Get(), L::eShaderReadOnlyOptimal, L::eGeneral, kShaderRead, kShaderReadWrite);
	Barrier(command, mask.Get(), L::eUndefined, L::eGeneral, kShaderRead, kShaderWrite);
	Barrier(command, offsets.Get(), L::eUndefined, L::eGeneral, kShaderRead, kShaderWrite);
	command.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
	command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, layout, 0, 1, &sets[pair.Current()], 0, nullptr);
	for (int32_t pass = 0; pass < 2; pass++) {
		numbers.pass = pass;
		command.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(numbers), &numbers);
		command.dispatch(CheckGroups(guides.depth.width), CheckGroups(guides.depth.height), 1);
		if (pass == 0) {
			for (vk::Image i: {mask.Get(), offsets.Get()}) Barrier(command, i, L::eGeneral, L::eGeneral, kShaderWrite, kShaderRead);
		}
	}
	Barrier(command, motion.Get(), L::eGeneral, L::eShaderReadOnlyOptimal, kShaderReadWrite, kShaderRead);
	pair.Done(guides.seq);
}

} // namespace Picture::FrameGen::Fsr3
