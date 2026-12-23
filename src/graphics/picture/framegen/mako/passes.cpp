#include "graphics/picture/framegen/mako/passes.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/mako/gpuBuffer.h"
#include "graphics/picture/framegen/mako/shaders/makoCopy.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoFill.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoFlow.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHud.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudPasteHdr.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudPasteSdr.spv.h"
#include "graphics/picture/framegen/mako/shaders/makoHudless.spv.h"

namespace Picture::FrameGen::Mako {

const char* Passes::Create(const Model& model) {
	vk::SamplerCreateInfo nearest {};
	nearest.magFilter    = vk::Filter::eNearest;
	nearest.minFilter    = vk::Filter::eNearest;
	nearest.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	nearest.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	nearest.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	const auto sampler   = m_graphics.device.createSampler(nearest);
	if (sampler.result != vk::Result::eSuccess) return "sampler";
	m_sampler = sampler.value;
	if (!MakeLayouts()) return "pipeline layouts";
	if (!MakePipelines(model)) return "pipelines";
	vk::DescriptorPoolCreateInfo          info {};
	std::array<vk::DescriptorPoolSize, 3> sizes {{{vk::DescriptorType::eCombinedImageSampler, kRing * 8},
	                                              {vk::DescriptorType::eStorageImage, kRing * 5},
	                                              {vk::DescriptorType::eStorageBuffer, kRing * 13}}};
	info.maxSets       = kRing * static_cast<uint32_t>(Pass::Count);
	info.poolSizeCount = static_cast<uint32_t>(sizes.size());
	info.pPoolSizes    = sizes.data();
	const auto pool    = m_graphics.device.createDescriptorPool(info);
	if (pool.result != vk::Result::eSuccess) return "descriptor pool";
	m_pool = pool.value;
	return MakeSets() ? nullptr : "descriptor sets";
}

bool Passes::MakeLayouts() {
	constexpr auto kImage = vk::DescriptorType::eStorageImage, kSampled = vk::DescriptorType::eCombinedImageSampler, kBuffer = vk::DescriptorType::eStorageBuffer;
	bool           ok = true; // (one that fails does not keep the others from being made; Destroy takes what is there)
	ok &= MakeLayout(Pass::Copy, {kSampled, kImage}, 12);
	ok &= MakeLayout(Pass::Flow, {kBuffer, kBuffer}, sizeof(FlowConstants));
	ok &= MakeLayout(Pass::Fill, {kImage, kSampled, kSampled, kBuffer, kBuffer}, 28);
	ok &= MakeLayout(Pass::Transport, {kImage, kBuffer, kSampled, kSampled, kBuffer, kBuffer, kBuffer}, 36);
	ok &= MakeLayout(Pass::HudMask, {kSampled, kBuffer, kBuffer, kBuffer, kBuffer}, 48);
	ok &= MakeLayout(Pass::Hudless, {kBuffer, kImage}, 20);
	ok &= MakeLayout(Pass::Paste, {kImage, kSampled, kSampled}, 16);
	return ok;
}

bool Passes::MakeLayout(Pass pass, std::initializer_list<vk::DescriptorType> types, uint32_t push_bytes) {
	Layout& out = m_layouts[static_cast<size_t>(pass)];
	out.types   = types;
	std::vector<vk::DescriptorSetLayoutBinding> bindings;
	for (auto t: types) bindings.push_back({static_cast<uint32_t>(bindings.size()), t, 1, vk::ShaderStageFlagBits::eCompute, nullptr});
	vk::DescriptorSetLayoutCreateInfo set {};
	set.bindingCount    = static_cast<uint32_t>(bindings.size());
	set.pBindings       = bindings.data();
	const auto made_set = m_graphics.device.createDescriptorSetLayout(set);
	if (made_set.result != vk::Result::eSuccess) return false;
	out.set = made_set.value;
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, push_bytes};
	vk::PipelineLayoutCreateInfo pipe {};
	pipe.setLayoutCount         = 1;
	pipe.pSetLayouts            = &out.set;
	pipe.pushConstantRangeCount = 1;
	pipe.pPushConstantRanges    = &push;
	const auto made             = m_graphics.device.createPipelineLayout(pipe);
	if (made.result != vk::Result::eSuccess) return false;
	out.pipe = made.value;
	return true;
}

bool Passes::MakePipelines(const Model& model) {
	bool ok = true;
	ok &= MakePipeline(Program::Copy, Pass::Copy, kMakoCopySpv);
	ok &= MakePipeline(Program::Flow, Pass::Flow, kMakoFlowSpv);
	ok &= MakePipeline(Program::HudMask, Pass::HudMask, kMakoHudSpv);
	ok &= MakePipeline(Program::Fill, Pass::Fill, kMakoFillSpv);
	ok &= MakePipeline(Program::TransportSdr, Pass::Transport, model.transport_sdr);
	ok &= MakePipeline(Program::TransportHdr, Pass::Transport, model.transport_hdr);
	ok &= MakePipeline(Program::Hudless, Pass::Hudless, kMakoHudlessSpv);
	ok &= MakePipeline(Program::PasteSdr, Pass::Paste, kMakoHudPasteSdrSpv);
	ok &= MakePipeline(Program::PasteHdr, Pass::Paste, kMakoHudPasteHdrSpv);
	return ok;
}

bool Passes::MakePipeline(Program program, Pass pass, std::span<const uint32_t> code) {
	vk::ShaderModuleCreateInfo info {};
	info.codeSize     = code.size_bytes();
	info.pCode        = code.data();
	const auto module = m_graphics.device.createShaderModule(info);
	if (module.result != vk::Result::eSuccess) return false;
	vk::ComputePipelineCreateInfo pipeline {};
	pipeline.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	pipeline.stage.module = module.value;
	pipeline.stage.pName  = "main";
	pipeline.layout       = Of(pass).pipe;
	const auto made       = m_graphics.device.createComputePipeline(nullptr, pipeline);
	m_graphics.device.destroyShaderModule(module.value);
	if (made.result != vk::Result::eSuccess) return false;
	m_pipelines[static_cast<size_t>(program)] = made.value;
	return true;
}

bool Passes::MakeSets() {
	std::array<vk::DescriptorSetLayout, static_cast<size_t>(Pass::Count)> layouts;
	for (size_t i = 0; i < layouts.size(); i++) layouts[i] = m_layouts[i].set;
	for (auto& r: m_ring) {
		vk::DescriptorSetAllocateInfo info {};
		info.descriptorPool     = m_pool;
		info.descriptorSetCount = static_cast<uint32_t>(layouts.size());
		info.pSetLayouts        = layouts.data();
		const auto sets         = m_graphics.device.allocateDescriptorSets(info);
		if (sets.result != vk::Result::eSuccess) return false;
		for (size_t i = 0; i < layouts.size(); i++) r.sets[i] = sets.value[i];
	}
	return true;
}

void Passes::Destroy() {
	for (auto& p: m_pipelines) {
		if (p) m_graphics.device.destroyPipeline(p);
		p = nullptr;
	}
	for (auto& l: m_layouts) {
		if (l.pipe) m_graphics.device.destroyPipelineLayout(l.pipe);
		l.pipe = nullptr;
	}
	for (auto& l: m_layouts) {
		if (l.set) m_graphics.device.destroyDescriptorSetLayout(l.set);
		l.set = nullptr;
	}
	if (m_pool) m_graphics.device.destroyDescriptorPool(m_pool);
	if (m_sampler) m_graphics.device.destroySampler(m_sampler);
	m_pool    = nullptr;
	m_sampler = nullptr;
}

const Passes::Sets& Passes::Next() {
	const uint32_t i = m_next++ % kRing;
	Recording&     r = m_ring[i];
	if (r.tick != 0 && !m_scheduler.IsFree(r.tick)) m_scheduler.Wait(r.tick);
	m_handed_out.push_back(i);
	return r.sets;
}

void Passes::Submitted(uint64_t tick) {
	for (uint32_t i: m_handed_out) m_ring[i].tick = tick;
	m_handed_out.clear();
}

Passes::Program Passes::Of(Pass pass, bool hdr) {
	switch (pass) {
		case Pass::Copy: return Program::Copy;
		case Pass::Flow: return Program::Flow;
		case Pass::Transport: return hdr ? Program::TransportHdr : Program::TransportSdr;
		case Pass::HudMask: return Program::HudMask;
		case Pass::Fill: return Program::Fill;
		case Pass::Hudless: return Program::Hudless;
		case Pass::Paste: return hdr ? Program::PasteHdr : Program::PasteSdr;
		case Pass::Count: break;
	}
	return Program::Count;
}

void Passes::Bind(const Sets& sets, Pass pass, std::initializer_list<Binding> bindings) const {
	std::array<vk::WriteDescriptorSet, 7> w {};
	uint32_t                              n = 0;
	for (const auto& b: bindings) {
		w[n].dstSet          = sets[static_cast<size_t>(pass)];
		w[n].dstBinding      = n;
		w[n].descriptorCount = 1;
		w[n].descriptorType  = Of(pass).types[n];
		w[n].pImageInfo      = std::get_if<vk::DescriptorImageInfo>(&b);
		w[n].pBufferInfo     = std::get_if<vk::DescriptorBufferInfo>(&b);
		n++;
	}
	m_graphics.device.updateDescriptorSets(vk::ArrayProxy<const vk::WriteDescriptorSet>(n, w.data()), {});
}

void Passes::Begin(vk::CommandBuffer command, const Sets& sets, Pass pass, bool hdr) const {
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipelines[static_cast<size_t>(Of(pass, hdr))]);
	command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, Of(pass).pipe, 0, 1, &sets[static_cast<size_t>(pass)], 0, nullptr);
}

void Passes::Dispatch(vk::CommandBuffer command, Pass pass, const void* constants, uint32_t bytes, Groups groups) const {
	command.pushConstants(Of(pass).pipe, vk::ShaderStageFlagBits::eCompute, 0, bytes, constants);
	command.dispatch(groups.x, groups.y, 1);
}

void Passes::RecordFlow(vk::CommandBuffer command, const Sets& sets, FlowConstants constants) const {
	Begin(command, sets, Pass::Flow, false);
	for (uint32_t pass = 1; pass <= kFlowPasses; pass++) {
		if (pass > 1) PassBarrier(command);
		constants.pass = pass;
		Dispatch(command, Pass::Flow, &constants, sizeof(constants), Tiles8(static_cast<uint32_t>(constants.size[0]), static_cast<uint32_t>(constants.size[1])));
	}
}

} // namespace Picture::FrameGen::Mako
