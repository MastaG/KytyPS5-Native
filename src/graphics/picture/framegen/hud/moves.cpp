#include "graphics/picture/framegen/hud/moves.h"

#include "graphics/picture/framegen/hud/shaders/hudCells.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudClaim.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudMap.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudMatch.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudPutHdr.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudPutSdr.spv.h"
#include "graphics/picture/framegen/hud/shaders/hudSeek.spv.h"

#include <cstring>

namespace Picture::FrameGen::Hud {
namespace {

// hudBuffer.glsl: what is set to 0 before a frame, and the counts, which are never.
constexpr vk::DeviceSize kCountAt = 0, kBrokenAt = 8, kMovingAt = 24, kCountsAt = 32;
constexpr uint32_t       kCellSteps = 5, kGroup = 8;

// The bindings: the cells, the real frame, that without HUD, the generated picture, the guide buffer.
constexpr std::array kBindings {vk::DescriptorType::eStorageBuffer, vk::DescriptorType::eCombinedImageSampler, vk::DescriptorType::eCombinedImageSampler,
                                vk::DescriptorType::eStorageImage, vk::DescriptorType::eStorageBuffer};

void Wait(vk::CommandBuffer command, vk::PipelineStageFlags before, vk::PipelineStageFlags after) {
	constexpr auto    kWritten = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
	vk::MemoryBarrier all {};
	all.srcAccessMask = kWritten;
	all.dstAccessMask = kWritten | vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead;
	command.pipelineBarrier(before, after, {}, all, {}, {});
}
constexpr auto kShaders = vk::PipelineStageFlagBits::eComputeShader;
constexpr auto kCopies  = vk::PipelineStageFlagBits::eTransfer;

uint32_t Groups(uint32_t n) {
	return (n + kGroup - 1) / kGroup;
}

} // namespace

bool Moves::MakeBuffer(Buffer* out, vk::DeviceSize bytes, vk::BufferUsageFlags usage, bool read_back) {
	vk::BufferCreateInfo info {};
	info.size        = bytes;
	info.usage       = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	m_graphics.ShareWithPresentQueue(info); // (a real frame's cells are read with the next one, which can go over the other queue)
	VmaAllocationCreateInfo where {};
	where.usage = read_back ? VMA_MEMORY_USAGE_AUTO_PREFER_HOST : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
	if (read_back) {
		where.flags         = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
		where.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	}
	VmaAllocationInfo made {};
	VkBuffer          buffer = VK_NULL_HANDLE;
	if (vmaCreateBuffer(m_graphics.allocator, reinterpret_cast<const VkBufferCreateInfo*>(&info), &where, &buffer, &out->allocation, &made) != VK_SUCCESS) return false;
	out->buffer = buffer;
	out->mapped = made.pMappedData;
	return true;
}

bool Moves::MakeLayout() {
	vk::SamplerCreateInfo nearest {};
	nearest.magFilter = nearest.minFilter = vk::Filter::eNearest;
	nearest.addressModeU = nearest.addressModeV = nearest.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	const auto sampler = m_graphics.device.createSampler(nearest);
	if (sampler.result != vk::Result::eSuccess) return false;
	m_sampler = sampler.value;

	std::array<vk::DescriptorSetLayoutBinding, kBindings.size()> bindings;
	for (uint32_t i = 0; i < bindings.size(); i++) bindings[i] = {i, kBindings[i], 1, vk::ShaderStageFlagBits::eCompute, nullptr};
	vk::DescriptorSetLayoutCreateInfo set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = static_cast<uint32_t>(bindings.size());
	set.pBindings    = bindings.data();
	const auto made_set = m_graphics.device.createDescriptorSetLayout(set);
	if (made_set.result != vk::Result::eSuccess) return false;
	m_set = made_set.value;

	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Constants)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_set;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	const auto made = m_graphics.device.createPipelineLayout(layout);
	if (made.result != vk::Result::eSuccess) return false;
	m_layout = made.value;
	return true;
}

bool Moves::MakePipeline(Shader shader, const uint32_t* code, size_t bytes) {
	vk::ShaderModuleCreateInfo info {};
	info.codeSize     = bytes;
	info.pCode        = code;
	const auto module = m_graphics.device.createShaderModule(info);
	if (module.result != vk::Result::eSuccess) return false;
	vk::ComputePipelineCreateInfo pipeline {};
	pipeline.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	pipeline.stage.module = module.value;
	pipeline.stage.pName  = "main";
	pipeline.layout       = m_layout;
	const auto made       = m_graphics.device.createComputePipeline(nullptr, pipeline);
	m_graphics.device.destroyShaderModule(module.value);
	if (made.result != vk::Result::eSuccess) return false;
	m_pipelines[static_cast<size_t>(shader)] = made.value;
	return true;
}

const char* Moves::Make(const Wanted& wanted) {
	m_picture = wanted.picture;
	m_grid    = GridFor(m_picture);
	using U   = vk::BufferUsageFlagBits;
	if (!MakeBuffer(&m_cells, BufferBytes(m_grid), U::eStorageBuffer | U::eTransferDst | U::eTransferSrc, false) ||
	    !MakeBuffer(&m_counts, kCountBytes, U::eTransferDst, true)) {
		return "there is no memory for its buffer";
	}
	std::memset(m_counts.mapped, 0, kCountBytes);
	if (!MakeLayout()) return "its shaders could not be made";
	const struct {
		Shader          shader;
		const uint32_t* code;
		size_t          bytes;
	} shaders[] {{Shader::Map, kHudMapSpv, sizeof(kHudMapSpv)},          {Shader::Cells, kHudCellsSpv, sizeof(kHudCellsSpv)},
	             {Shader::Seek, kHudSeekSpv, sizeof(kHudSeekSpv)},       {Shader::Match, kHudMatchSpv, sizeof(kHudMatchSpv)},
	             {Shader::Claim, kHudClaimSpv, sizeof(kHudClaimSpv)},    {Shader::PutSdr, kHudPutSdrSpv, sizeof(kHudPutSdrSpv)},
	             {Shader::PutHdr, kHudPutHdrSpv, sizeof(kHudPutHdrSpv)}};
	for (const auto& s: shaders) {
		if (!MakePipeline(s.shader, s.code, s.bytes)) return "its shaders could not be made";
	}
	return nullptr;
}

Moves::~Moves() {
	auto& d = m_graphics.device;
	for (auto p: m_pipelines) {
		if (p) d.destroyPipeline(p);
	}
	if (m_layout) d.destroyPipelineLayout(m_layout);
	if (m_set) d.destroyDescriptorSetLayout(m_set);
	if (m_sampler) d.destroySampler(m_sampler);
	for (auto* b: {&m_cells, &m_counts}) {
		if (b->buffer) vmaDestroyBuffer(m_graphics.allocator, static_cast<VkBuffer>(b->buffer), b->allocation);
	}
}

Counts Moves::Counted() const {
	Counts counts;
	std::memcpy(&counts, m_counts.mapped, sizeof(counts));
	return counts;
}

void Moves::Bind(vk::CommandBuffer command, const Seen& real, const Seen& without_hud, vk::ImageView out, vk::Buffer guides) const {
	const vk::DescriptorBufferInfo cells {m_cells.buffer, 0, VK_WHOLE_SIZE}, guide {guides, 0, VK_WHOLE_SIZE};
	const vk::DescriptorImageInfo  a {m_sampler, real.view, real.layout}, b {m_sampler, without_hud.view, without_hud.layout}, c {nullptr, out, vk::ImageLayout::eGeneral};
	std::array<vk::WriteDescriptorSet, kBindings.size()> writes {};
	uint32_t                                             n   = 0;
	const auto                                           add = [&](uint32_t binding, const vk::DescriptorBufferInfo* buffer, const vk::DescriptorImageInfo* image) {
                writes[n].dstBinding      = binding;
                writes[n].descriptorCount = 1;
                writes[n].descriptorType  = kBindings[binding];
                writes[n].pBufferInfo     = buffer;
                writes[n].pImageInfo      = image;
                n++;
	};
	add(0, &cells, nullptr);
	add(1, nullptr, &a);
	add(2, nullptr, &b);
	if (out) add(3, nullptr, &c);
	if (guides) add(4, &guide, nullptr);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_layout, 0, n, writes.data());
}

void Moves::Run(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step, uint32_t x, uint32_t y) const {
	constants.step = step;
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipelines[static_cast<size_t>(shader)]);
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(constants), &constants);
	command.dispatch(x, y, 1);
}

void Moves::Look(vk::CommandBuffer command, Constants constants, bool follows, const Seen& real, const Seen& without_hud, vk::Buffer guides) {
	const uint32_t x = Groups(m_grid.cells.w), y = Groups(m_grid.cells.h);
	Wait(command, kShaders, kCopies);
	if (m_new) command.fillBuffer(m_cells.buffer, 0, kListBytes, 0);
	if (!m_new) {
		command.fillBuffer(m_cells.buffer, kCountAt + 4 * constants.turn, 4, 0);
		command.fillBuffer(m_cells.buffer, kBrokenAt + 4 * constants.turn, 4, 0);
		command.fillBuffer(m_cells.buffer, kMovingAt, 4, 0);
	}
	m_new = false;
	Wait(command, kCopies, kShaders);
	Bind(command, real, without_hud, nullptr, guides);
	const uint32_t map = m_grid.cell == 4 ? 2 : 1; // cells a side of one of hudMap.comp's groups
	Run(command, Shader::Map, constants, 0, (m_grid.cells.w + map - 1) / map, (m_grid.cells.h + map - 1) / map);
	for (uint32_t step = 0; step < kCellSteps; step++) {
		Wait(command, kShaders, kShaders);
		Run(command, Shader::Cells, constants, step, x, y);
	}
	if (!follows) return; // (its elements are there for the next frame)
	Run(command, Shader::Seek, constants, 0, 1, 1); // (it reads the vectors alone)
	Wait(command, kShaders, kShaders);
	Run(command, Shader::Seek, constants, 1, kElements, 1);
	Wait(command, kShaders, kShaders);
	Run(command, Shader::Match, constants, 0, kElements, 1);
	for (uint32_t step = 0; step < 3; step++) {
		Wait(command, kShaders, kShaders);
		Run(command, Shader::Claim, constants, step, kElements / 64, 1);
	}
	Wait(command, kShaders, kCopies);
	command.copyBuffer(m_cells.buffer, m_counts.buffer, vk::BufferCopy {kCountsAt, 0, kCountBytes});
}

void Moves::Put(vk::CommandBuffer command, Constants constants, bool ten_bit, const Seen& real, const Seen& without_hud, vk::ImageView out) {
	Wait(command, kShaders, kShaders);
	Bind(command, real, without_hud, out, nullptr);
	const Shader shader = ten_bit ? Shader::PutHdr : Shader::PutSdr;
	Run(command, shader, constants, 0, Groups(m_grid.cells.w), Groups(m_grid.cells.h));
	Wait(command, kShaders, kShaders);
	Run(command, shader, constants, 1, Groups(m_picture.w), Groups(m_picture.h));
}

} // namespace Picture::FrameGen::Hud
