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

// hudBuffer.glsl: the groups of the passes that run only where there is something for them ...
struct IndirectGroups {
	uint32_t x = 0, y = 1, z = 1, n = 0, unused[4] {};
};
constexpr vk::DeviceSize kOfHud = 0, kOfCells = 32, kOfElements = 64, kOfClaims = 96, kOfBlocks = 128, kGroupBytes = 160;
static_assert(sizeof(IndirectGroups) == kOfCells && kGroupBytes == 5 * sizeof(IndirectGroups));
constexpr uint32_t       kBlockRow = 64; // kRow of hudPut.comp
// ... what is set to 0 before a frame, and the counts, which are never.
constexpr vk::DeviceSize kCountAt = kGroupBytes, kBrokenAt = kGroupBytes + 8, kMovingAt = kGroupBytes + 24, kCountsAt = kGroupBytes + 32;
constexpr uint32_t       kCellSteps = 5, kGroup = 8;

// The bindings: the cells, the real frame, that without HUD, the generated picture, the guide buffer.
constexpr std::array kBindings {vk::DescriptorType::eStorageBuffer, vk::DescriptorType::eCombinedImageSampler, vk::DescriptorType::eCombinedImageSampler,
                                vk::DescriptorType::eStorageImage, vk::DescriptorType::eStorageBuffer};

constexpr auto kShaders = vk::PipelineStageFlagBits::eComputeShader;
constexpr auto kCopies  = vk::PipelineStageFlagBits::eTransfer;
constexpr auto kGroups  = vk::PipelineStageFlagBits::eDrawIndirect; // the reading of an indirect dispatch's groups; a compute queue has this stage, too

void Wait(vk::CommandBuffer command, vk::PipelineStageFlags before, vk::PipelineStageFlags after) {
	using A = vk::AccessFlagBits;
	vk::MemoryBarrier all {}; // (each stage with its own kinds of access alone: Vulkan allows no others)
	if (before & kShaders) all.srcAccessMask |= A::eShaderWrite;
	if (before & kCopies) all.srcAccessMask |= A::eTransferWrite;
	if (after & kShaders) all.dstAccessMask |= A::eShaderRead | A::eShaderWrite;
	if (after & kCopies) all.dstAccessMask |= A::eTransferRead | A::eTransferWrite;
	if (after & kGroups) all.dstAccessMask |= A::eIndirectCommandRead;
	command.pipelineBarrier(before, after, {}, all, {}, {});
}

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
	if (!MakeBuffer(&m_cells, BufferBytes(m_grid), U::eStorageBuffer | U::eIndirectBuffer | U::eTransferDst | U::eTransferSrc, false) ||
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

void Moves::Set(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step) const {
	constants.step = step;
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipelines[static_cast<size_t>(shader)]);
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(constants), &constants);
}
void Moves::Run(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step, uint32_t x, uint32_t y) const {
	Set(command, shader, constants, step);
	command.dispatch(x, y, 1);
}
void Moves::RunFor(vk::CommandBuffer command, Shader shader, Constants& constants, uint32_t step, vk::DeviceSize groups) const {
	Set(command, shader, constants, step);
	command.dispatchIndirect(m_cells.buffer, groups);
}

// The shaders write the groups with either way, so that the way can change between a Look and its Put.
void Moves::Look(vk::CommandBuffer command, Constants constants, bool follows, bool skip, const Seen& real, const Seen& without_hud, vk::Buffer guides) {
	const uint32_t x = Groups(m_grid.cells.w), y = Groups(m_grid.cells.h);
	const auto     next = [&] { Wait(command, kShaders, skip ? kShaders | kGroups : vk::PipelineStageFlags {kShaders}); };
	const auto     run  = [&](Shader shader, uint32_t step, vk::DeviceSize where, uint32_t all_x, uint32_t all_y) {
		if (skip) return RunFor(command, shader, constants, step, where);
		Run(command, shader, constants, step, all_x, all_y);
	};
	Wait(command, kShaders, kCopies);
	const std::array<IndirectGroups, 5> none {{{.y = y}, {.y = y}, {}, {}, {.x = kBlockRow, .y = 0}}};
	static_assert(sizeof(none) == kGroupBytes);
	command.updateBuffer(m_cells.buffer, 0, sizeof(none), none.data());
	if (m_new) command.fillBuffer(m_cells.buffer, kGroupBytes, kListBytes - kGroupBytes, 0);
	if (!m_new) {
		command.fillBuffer(m_cells.buffer, kCountAt + 4 * constants.turn, 4, 0);
		command.fillBuffer(m_cells.buffer, kBrokenAt + 4 * constants.turn, 4, 0);
		command.fillBuffer(m_cells.buffer, kMovingAt, 4, 0);
	}
	m_new = false;
	Wait(command, kShaders | kCopies, kShaders);
	Bind(command, real, without_hud, nullptr, guides);
	const uint32_t map = m_grid.cell == 4 ? 2 : 1; // cells a side of one of hudMap.comp's groups
	Run(command, Shader::Map, constants, 0, (m_grid.cells.w + map - 1) / map, (m_grid.cells.h + map - 1) / map);
	for (uint32_t step = 0; step < kCellSteps; step++) {
		next();
		run(Shader::Cells, step, step + 1 < kCellSteps ? kOfHud : kOfCells, x, y); // (the last one is for what is pasted, too: Put reads its words)
	}
	if (!follows) return; // (its elements are there for the next frame)
	Run(command, Shader::Seek, constants, 0, 1, 1); // (it reads the vectors, and what the cells' step 3 has counted)
	next();
	run(Shader::Seek, 1, kOfElements, kElements, 1);
	next();
	run(Shader::Match, 0, kOfElements, kElements, 1);
	for (uint32_t step = 0; step < 3; step++) {
		next();
		run(Shader::Claim, step, kOfClaims, kElements / 64, 1);
	}
	Wait(command, kShaders, kCopies);
	command.copyBuffer(m_cells.buffer, m_counts.buffer, vk::BufferCopy {kCountsAt, 0, kCountBytes});
}

void Moves::Put(vk::CommandBuffer command, Constants constants, bool ten_bit, bool skip, const Seen& real, const Seen& without_hud, vk::ImageView out) {
	const Shader shader = ten_bit ? Shader::PutHdr : Shader::PutSdr;
	if (skip) {
		Wait(command, kShaders, kCopies);
		constexpr IndirectGroups kNone {.x = kBlockRow, .y = 0}; // (the list may be that of the picture before, between the same two frames)
		command.updateBuffer(m_cells.buffer, kOfBlocks, sizeof(kNone), &kNone);
		Wait(command, kShaders | kCopies, kShaders | kGroups);
		Bind(command, real, without_hud, out, nullptr);
		RunFor(command, shader, constants, 2, kOfCells);
		Wait(command, kShaders, kShaders | kGroups);
		RunFor(command, shader, constants, 3, kOfBlocks);
		return;
	}
	Wait(command, kShaders, kShaders);
	Bind(command, real, without_hud, out, nullptr);
	Run(command, shader, constants, 0, Groups(m_grid.cells.w), Groups(m_grid.cells.h));
	Wait(command, kShaders, kShaders);
	Run(command, shader, constants, 1, Groups(m_picture.w), Groups(m_picture.h));
}

} // namespace Picture::FrameGen::Hud
