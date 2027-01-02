#include "graphics/picture/framegen/xefg/graph.h"

#include <algorithm>
#include <cstring>

namespace Picture::FrameGen::Xefg {
namespace {

constexpr vk::ImageSubresourceRange Whole(uint32_t layers) {
	return {vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers};
}

vk::DescriptorType TypeOf(Binding kind) {
	switch (kind) {
		case Binding::StorageBuffer: return vk::DescriptorType::eStorageBuffer;
		case Binding::UniformBuffer: return vk::DescriptorType::eUniformBuffer;
		case Binding::SampledImage: return vk::DescriptorType::eSampledImage;
		case Binding::StorageImage: return vk::DescriptorType::eStorageImage;
		case Binding::Sampler: break;
	}
	return vk::DescriptorType::eSampler;
}

vk::Format FormatOf(uint32_t format) {
	switch (format) {
		case 3: return vk::Format::eR32G32B32A32Uint;
		case 17: return vk::Format::eR32G32Uint;
		case 24: return vk::Format::eA2B10G10R10UnormPack32;
		case 28: return vk::Format::eR8G8B8A8Unorm;
		case 41: return vk::Format::eR32Sfloat;
		case 52: return vk::Format::eR8G8Sint;
		case 61: return vk::Format::eR8Unorm;
		default: return vk::Format::eUndefined;
	}
}

std::vector<uint32_t> WithOutputs(std::vector<uint32_t> words, bool hdr) {
	constexpr uint32_t kRgba32f = 1, kRgba8 = 4, kRgb10A2 = 11, kRg32i = 25, kRg8i = 27, kExtendedFormats = 49;
	bool               has = false, needs = false;
	for (size_t at = 5; at < words.size();) {
		const uint32_t op = words[at] & 0xffffu, n = words[at] >> 16;
		if (n == 0 || at + n > words.size()) break;
		if (op == 17 && words[at + 1] == kExtendedFormats) has = true;
		if (op == 25 && n > 8 && words[at + 7] == 2) {
			uint32_t& format = words[at + 8];
			if (format == kRg32i) {
				format = kRg8i;
				needs  = true;
			} else if (format == kRgba32f) {
				format = hdr ? kRgb10A2 : kRgba8;
				needs  = needs || hdr;
			}
		}
		at += n;
	}
	if (needs && !has) words.insert(words.begin() + 5, {0x20011u, kExtendedFormats});
	return words;
}

void Barrier(vk::CommandBuffer command) {
	constexpr auto    kReads  = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eUniformRead | vk::AccessFlagBits::eTransferRead;
	constexpr auto    kWrites = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
	constexpr auto    kStages = vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer;
	vk::MemoryBarrier all {};
	all.srcAccessMask = kWrites;
	all.dstAccessMask = kReads | kWrites;
	command.pipelineBarrier(kStages, kStages, {}, all, {}, {});
}

} // namespace

bool Graph::MakeSampler(const SamplerOf& from, vk::Sampler* out) {
	vk::SamplerCreateInfo info {};
	info.magFilter    = (from.filter & 4u) != 0 ? vk::Filter::eLinear : vk::Filter::eNearest;
	info.minFilter    = (from.filter & 16u) != 0 ? vk::Filter::eLinear : vk::Filter::eNearest;
	info.mipmapMode   = (from.filter & 1u) != 0 ? vk::SamplerMipmapMode::eLinear : vk::SamplerMipmapMode::eNearest;
	info.addressModeU = static_cast<vk::SamplerAddressMode>(from.address_u - 1);
	info.addressModeV = static_cast<vk::SamplerAddressMode>(from.address_v - 1);
	info.addressModeW = static_cast<vk::SamplerAddressMode>(from.address_w - 1);
	info.mipLodBias   = from.mip_bias;
	info.minLod       = from.min_lod;
	info.maxLod       = from.max_lod;
	info.borderColor  = static_cast<vk::BorderColor>(from.border * 2);
	const auto made   = graphics_.device.createSampler(info);
	*out              = made.value;
	return made.result == vk::Result::eSuccess;
}

bool Graph::MakePipeline(const Kernel& kernel) {
	const auto& program = *kernel.program;
	if (pipelines_.contains(program.id)) return true;
	Pipeline&                                   p = pipelines_[program.id];
	std::vector<vk::DescriptorSetLayoutBinding> bindings;
	for (const auto& s: program.slots) {
		p.types.push_back(TypeOf(s.kind));
		bindings.push_back({s.binding, p.types.back(), 1, vk::ShaderStageFlagBits::eCompute, nullptr});
	}
	if (kernel.sampler && !MakeSampler(*kernel.sampler, &p.sampler)) return false;
	vk::DescriptorSetLayoutCreateInfo set {};
	set.bindingCount    = static_cast<uint32_t>(bindings.size());
	set.pBindings       = bindings.data();
	const auto made_set = graphics_.device.createDescriptorSetLayout(set);
	if (made_set.result != vk::Result::eSuccess) return false;
	p.set = made_set.value;
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eCompute, 0, program.push};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &p.set;
	layout.pushConstantRangeCount = program.push != 0 ? 1 : 0;
	layout.pPushConstantRanges    = &push;
	const auto made_layout        = graphics_.device.createPipelineLayout(layout);
	if (made_layout.result != vk::Result::eSuccess) return false;
	p.layout                               = made_layout.value;
	const auto                 code        = WithOutputs(program.words, hdr_);
	vk::ShaderModuleCreateInfo module_info = {};
	module_info.codeSize                   = code.size() * 4;
	module_info.pCode                      = code.data();
	const auto module                      = graphics_.device.createShaderModule(module_info);
	if (module.result != vk::Result::eSuccess) return false;
	vk::ComputePipelineCreateInfo info {};
	info.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	info.stage.module = module.value;
	info.stage.pName  = "main";
	info.layout       = p.layout;
	const auto made   = graphics_.device.createComputePipeline(nullptr, info);
	graphics_.device.destroyShaderModule(module.value);
	p.program = made.value;
	return made.result == vk::Result::eSuccess;
}

bool Graph::MakeImage(uint32_t index, const Tensor& tensor) {
	const auto format = FormatOf(tensor.format);
	if (format == vk::Format::eUndefined) return false;
	Image& out = images_[index];
	out.layers = tensor.layers;
	vk::ImageCreateInfo info {};
	info.imageType     = vk::ImageType::e2D;
	info.format        = format;
	info.extent        = vk::Extent3D {tensor.width, tensor.height, 1};
	info.mipLevels     = 1;
	info.arrayLayers   = tensor.layers;
	info.samples       = vk::SampleCountFlagBits::e1;
	info.tiling        = vk::ImageTiling::eOptimal;
	info.initialLayout = vk::ImageLayout::eUndefined;
	info.sharingMode   = vk::SharingMode::eExclusive;
	info.usage         = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	if (tensor.data.empty()) info.usage |= vk::ImageUsageFlagBits::eStorage;
	if (format == vk::Format::eR8G8Sint) info.flags = vk::ImageCreateFlagBits::eMutableFormat;
	if (both_queues_) graphics_.ShareWithPresentQueue(info);
	if (!graphics_.CreateImage(info, out.image)) return false;
	vk::ImageViewCreateInfo view {};
	view.image            = out.image.image;
	view.viewType         = tensor.layers > 1 ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D;
	view.format           = format;
	view.subresourceRange = Whole(tensor.layers);
	const auto made       = graphics_.device.createImageView(view);
	out.view              = made.value;
	bytes_ += graphics_.device.getImageMemoryRequirements(out.image.image).size;
	return made.result == vk::Result::eSuccess;
}

bool Graph::MakeArrayView(Image& image) {
	if (image.layers != 1 || image.array) return true;
	vk::ImageViewCreateInfo view {};
	view.image            = image.image.image;
	view.viewType         = vk::ImageViewType::e2DArray;
	view.format           = image.image.format == vk::Format::eR8G8Sint ? vk::Format::eR8G8Uint : image.image.format;
	view.subresourceRange = Whole(1);
	const auto made       = graphics_.device.createImageView(view);
	image.array           = made.value;
	return made.result == vk::Result::eSuccess;
}

bool Graph::MakeTensor(const View& view, const std::vector<Tensor>& tensors) {
	if (view.index < kExternals) return true;
	if (view.index - kExternals >= tensors.size()) return false;
	const auto& t = tensors[view.index - kExternals];
	if (t.format == 0) {
		if (buffers_.contains(view.index)) return true;
		if (t.width == 0 || t.data.size() > t.width) return false;
		constexpr auto kUse = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eTransferDst;
		bytes_ += t.width;
		return buffers_[view.index].Create(graphics_, (vk::DeviceSize {t.width} + 3) & ~vk::DeviceSize {3}, kUse, false, both_queues_);
	}
	if (!images_.contains(view.index) && !MakeImage(view.index, t)) return false;
	return !view.array || MakeArrayView(images_[view.index]);
}

bool Graph::MakeUploads(const std::vector<Tensor>& tensors) {
	vk::DeviceSize bytes = 0;
	const auto     add   = [&](uint32_t index) {
        const auto n = tensors[index - kExternals].data.size();
        if (n == 0) return;
        uploads_.push_back({index, bytes, n});
        bytes += (n + 15) & ~size_t {15};
	};
	for (const auto& b: buffers_) add(b.first);
	for (const auto& i: images_) add(i.first);
	if (bytes == 0) return true;
	if (!staging_.Create(graphics_, bytes, vk::BufferUsageFlagBits::eTransferSrc, true, both_queues_) || staging_.mapped == nullptr) return false;
	std::memset(staging_.mapped, 0, bytes);
	for (const auto& u: uploads_) std::memcpy(static_cast<uint8_t*>(staging_.mapped) + u.offset, tensors[u.index - kExternals].data.data(), u.bytes);
	return vmaFlushAllocation(graphics_.allocator, staging_.allocation, 0, VK_WHOLE_SIZE) == VK_SUCCESS;
}

bool Graph::MakePools(size_t dispatches) {
	const auto                              sets = static_cast<uint32_t>(dispatches + 8);
	std::array<vk::DescriptorPoolSize, 5>   sizes {{{vk::DescriptorType::eStorageBuffer, sets * 8},
	                                                {vk::DescriptorType::eUniformBuffer, sets * 4},
	                                                {vk::DescriptorType::eSampledImage, sets * 12},
	                                                {vk::DescriptorType::eStorageImage, sets * 8},
	                                                {vk::DescriptorType::eSampler, sets * 2}}};
	for (auto& r: ring_) {
		vk::DescriptorPoolCreateInfo info {};
		info.maxSets       = sets;
		info.poolSizeCount = static_cast<uint32_t>(sizes.size());
		info.pPoolSizes    = sizes.data();
		const auto made    = graphics_.device.createDescriptorPool(info);
		if (made.result != vk::Result::eSuccess) return false;
		r.pool = made.value;
	}
	return true;
}

bool Graph::Make(const Recorded& first, std::string* why) {
	size_t dispatches = 0;
	for (const auto& w: first.work) {
		if (const auto* c = std::get_if<Clear>(&w)) {
			if (MakeTensor({c->index, false}, first.tensors)) continue;
			*why = "a buffer of the model";
			return false;
		}
		const auto& d = std::get<Dispatch>(w);
		dispatches++;
		for (size_t i = 0; i < d.views.size(); i++) {
			if (d.kernel->program->slots[i].kind == Binding::Sampler || MakeTensor(d.views[i], first.tensors)) continue;
			*why = "an image or a buffer of the model";
			return false;
		}
		if (!MakePipeline(*d.kernel)) {
			*why = "pipeline " + std::to_string(d.kernel->program->id);
			return false;
		}
	}
	if (MakeUploads(first.tensors) && MakePools(dispatches)) return true;
	*why = "memory for the model";
	return false;
}

void Graph::Begin(vk::CommandBuffer command) {
	std::vector<vk::ImageMemoryBarrier> fresh;
	for (const auto& [index, i]: images_) {
		vk::ImageMemoryBarrier b {};
		b.dstAccessMask       = vk::AccessFlagBits::eTransferWrite;
		b.oldLayout           = vk::ImageLayout::eUndefined;
		b.newLayout           = vk::ImageLayout::eGeneral;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image               = i.image.image;
		b.subresourceRange    = Whole(i.layers);
		fresh.push_back(b);
	}
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, fresh);
	for (const auto& [index, i]: images_) {
		if (std::any_of(uploads_.begin(), uploads_.end(), [n = index](const Upload& u) { return u.index == n; })) continue;
		const vk::ClearColorValue zero {};
		command.clearColorImage(i.image.image, vk::ImageLayout::eGeneral, zero, Whole(i.layers));
	}
	for (const auto& b: buffers_) command.fillBuffer(b.second.buffer, 0, VK_WHOLE_SIZE, 0);
	Barrier(command);
	for (const auto& u: uploads_) {
		if (const auto b = buffers_.find(u.index); b != buffers_.end()) {
			const vk::BufferCopy whole {u.offset, 0, std::min((u.bytes + 3) & ~vk::DeviceSize {3}, b->second.size)};
			command.copyBuffer(staging_.buffer, b->second.buffer, whole);
			continue;
		}
		const auto&         i = images_[u.index];
		vk::BufferImageCopy whole {};
		whole.bufferOffset     = u.offset;
		whole.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		whole.imageExtent      = i.image.extent;
		command.copyBufferToImage(staging_.buffer, i.image.image, vk::ImageLayout::eGeneral, whole);
	}
	Barrier(command);
}

bool Graph::RecordOne(vk::CommandBuffer command, const Views& views, const Dispatch& d, vk::DescriptorPool pool, std::string* why) {
	const auto& program = *d.kernel->program;
	const auto  found   = pipelines_.find(program.id);
	if (found == pipelines_.end()) {
		*why = "a pass that is new";
		return false;
	}
	const auto&                   p = found->second;
	vk::DescriptorSetAllocateInfo ask {};
	ask.descriptorPool     = pool;
	ask.descriptorSetCount = 1;
	ask.pSetLayouts        = &p.set;
	const auto set         = graphics_.device.allocateDescriptorSets(ask);
	if (set.result != vk::Result::eSuccess) {
		*why = "descriptor sets";
		return false;
	}
	std::array<vk::DescriptorImageInfo, 17>  images {};
	std::array<vk::DescriptorBufferInfo, 17> buffers {};
	std::array<vk::WriteDescriptorSet, 17>   writes {};
	const auto                               count = static_cast<uint32_t>(program.slots.size());
	for (uint32_t i = 0; i < count; i++) {
		const View v              = d.views[i];
		writes[i].dstSet          = set.value[0];
		writes[i].dstBinding      = program.slots[i].binding;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType  = p.types[i];
		writes[i].pImageInfo      = &images[i];
		writes[i].pBufferInfo     = &buffers[i];
		bool there                = true;
		switch (program.slots[i].kind) {
			case Binding::Sampler:
				images[i].sampler = p.sampler;
				there             = static_cast<bool>(p.sampler);
				break;
			case Binding::StorageBuffer:
			case Binding::UniformBuffer: {
				const auto b = buffers_.find(v.index);
				there        = b != buffers_.end();
				if (there) buffers[i] = vk::DescriptorBufferInfo {b->second.buffer, 0, VK_WHOLE_SIZE};
				break;
			}
			default: {
				const auto t          = images_.find(v.index);
				images[i].imageLayout = vk::ImageLayout::eGeneral;
				if (v.index < kExternals) {
					images[i].imageView = views[v.index];
				} else if (t != images_.end()) {
					images[i].imageView = v.array && t->second.array ? t->second.array : t->second.view;
				}
				there = static_cast<bool>(images[i].imageView);
			}
		}
		if (!there) {
			*why = "what pass " + std::to_string(program.id) + " reads";
			return false;
		}
	}
	graphics_.device.updateDescriptorSets(vk::ArrayProxy<const vk::WriteDescriptorSet>(count, writes.data()), {});
	command.bindPipeline(vk::PipelineBindPoint::eCompute, p.program);
	command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, p.layout, 0, 1, set.value.data(), 0, nullptr);
	if (program.push != 0) command.pushConstants(p.layout, vk::ShaderStageFlagBits::eCompute, 0, program.push, d.push.data());
	command.dispatch(d.groups[0], d.groups[1], d.groups[2]);
	return true;
}

bool Graph::Record(vk::CommandBuffer command, const Views& views, const std::vector<Work>& work, std::string* why) {
	auto& r = ring_[next_];
	if (r.tick != 0) wait_(r.tick);
	open_ = true;
	if (graphics_.device.resetDescriptorPool(r.pool) != vk::Result::eSuccess) {
		*why = "descriptor pool";
		return false;
	}
	if (!begun_) Begin(command);
	begun_ = true;
	if (++recorded_ == 2 * kRing) staging_.Destroy(graphics_);
	for (const auto& w: work) {
		Barrier(command);
		if (const auto* c = std::get_if<Clear>(&w)) {
			const auto b = buffers_.find(c->index);
			if (b == buffers_.end()) {
				*why = "a buffer that is new";
				return false;
			}
			command.fillBuffer(b->second.buffer, 0, VK_WHOLE_SIZE, 0);
		} else if (!RecordOne(command, views, std::get<Dispatch>(w), r.pool, why)) {
			return false;
		}
	}
	Barrier(command);
	return true;
}

void Graph::Submitted(uint64_t tick) {
	if (!open_) return;
	open_             = false;
	ring_[next_].tick = tick;
	next_             = (next_ + 1) % kRing;
}

void Graph::Destroy() {
	const auto& d = graphics_.device;
	for (auto& [id, p]: pipelines_) {
		if (p.program) d.destroyPipeline(p.program);
		if (p.layout) d.destroyPipelineLayout(p.layout);
		if (p.set) d.destroyDescriptorSetLayout(p.set);
		if (p.sampler) d.destroySampler(p.sampler);
	}
	pipelines_.clear();
	for (auto& [index, i]: images_) {
		if (i.array) d.destroyImageView(i.array);
		if (i.view) d.destroyImageView(i.view);
		if (i.image.image) graphics_.DeleteImage(i.image);
	}
	images_.clear();
	for (auto& b: buffers_) b.second.Destroy(graphics_);
	buffers_.clear();
	staging_.Destroy(graphics_);
	for (auto& r: ring_) {
		if (r.pool) d.destroyDescriptorPool(r.pool);
		r = {};
	}
}

} // namespace Picture::FrameGen::Xefg
