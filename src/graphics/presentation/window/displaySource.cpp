#include "graphics/presentation/window/displaySource.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "kernel/memory.h"

#include <bit>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

namespace Libs::Graphics {

DisplaySource::DisplaySource(GraphicContext& graphics, CommandScheduler& scheduler)
    : m_graphics(graphics), m_scheduler(scheduler), m_params(graphics, scheduler, MemoryUsage::Stream, 64 * 1024) {}

DisplaySource::~DisplaySource() {
	for (const auto& [inode, import]: m_imports) {
		m_graphics.device.destroyBuffer(import.buffer);
		m_graphics.device.freeMemory(import.memory);
	}
}

template <typename T>
void DisplaySource::DropLater(std::unique_ptr<T>& buffer) {
	if (buffer != nullptr) {
		m_scheduler.DeferOperation([owner = std::move(buffer)]() mutable { owner.reset(); });
	}
}

bool DisplaySource::Detile(const ImageInfo& info, DisplayUpload* out) {
	if (info.metadata.compression != VideoOutCompression::Uncompressed || info.HasMetadata() || info.samples > 1 ||
	    info.resources.layers != 1 || info.LinearSize() == 0 ||
	    !GuestRange {info.data.address, info.data.size}.Valid()) {
		return false;
	}
	auto copies = info.BufferCopies(0);
	if (copies.empty()) {
		return false;
	}
	for (const auto& copy: copies) {
		if (copy.imageSubresource.mipLevel != 0 || copy.imageSubresource.baseArrayLayer != 0 || copy.imageSubresource.layerCount != 1 ||
		    copy.imageOffset != vk::Offset3D {} || copy.imageExtent.width > info.extent.width ||
		    copy.imageExtent.height > info.extent.height) {
			return false;
		}
	}
	auto [source, source_offset] = FromNative(info.data.address, info.data.size);
	if (!source) {
		std::tie(source, source_offset) = FromCpu(info.data.address, info.data.size);
	}
	if (!source) {
		return false;
	}
	if (m_tiler == nullptr) {
		m_tiler = std::make_unique<TileManager>(m_graphics, m_scheduler, m_params);
	}
	m_idle            = 0;
	const auto linear = m_tiler->Detile(source, source_offset, info); // (with the format's colour transform)
	for (auto& copy: copies) {
		copy.bufferOffset += linear.offset;
	}
	*out = {linear.buffer, linear.offset, linear.size, std::move(copies)};
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DisplayReadBytes, linear.size);
	return true;
}

void DisplaySource::Idle() {
	if (m_idle < kIdleFlips && ++m_idle == kIdleFlips) {
		DropLater(m_tiler); // its scratch buffer is as large as the picture
		DropLater(m_mirror);
		DropLater(m_upload);
	}
}

std::pair<vk::Buffer, uint64_t> DisplaySource::FromNative(uint64_t vaddr, uint64_t size) {
	std::vector<NativeGpu::NativeDmabufPiece> pieces;
	if (!m_graphics.dma_buf_import_enabled || !NativeGpu::ShadowDmabufPieces(vaddr, size, pieces) || pieces.empty()) {
		return {};
	}
	std::vector<vk::Buffer> sources;
	for (const auto& piece: pieces) {
		const vk::Buffer buffer = Import(piece.fd, piece.bo_size);
		if (!buffer) {
			return {};
		}
		sources.push_back(buffer);
	}
	DropLater(m_upload);
	if (pieces.size() == 1 && pieces[0].len >= size) {
		return {sources[0], pieces[0].bo_offset};
	}
	if (m_mirror == nullptr || m_mirror->Size() < size) {
		DropLater(m_mirror);
		m_mirror = std::make_unique<Buffer>(m_graphics, m_scheduler, MemoryUsage::DeviceLocal, 0, AllFlags, Common::AlignUp(size, 1024 * 1024));
	}
	const auto               command = m_scheduler.Current().Handle();
	vk::BufferMemoryBarrier2 barrier {};
	barrier.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.srcAccessMask       = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	barrier.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
	barrier.dstAccessMask       = vk::AccessFlagBits2::eTransferWrite;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer              = m_mirror->Handle();
	barrier.size                = size;
	vk::DependencyInfo dependency {};
	dependency.bufferMemoryBarrierCount = 1;
	dependency.pBufferMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
	uint64_t at = 0;
	for (size_t i = 0; i < pieces.size(); i++) {
		const vk::BufferCopy copy {pieces[i].bo_offset, at, pieces[i].len};
		command.copyBuffer(sources[i], m_mirror->Handle(), 1, &copy);
		at += pieces[i].len;
	}
	barrier.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	barrier.dstStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.dstAccessMask = vk::AccessFlagBits2::eMemoryRead;
	command.pipelineBarrier2(dependency);
	return {m_mirror->Handle(), 0};
}

std::pair<vk::Buffer, uint64_t> DisplaySource::FromCpu(uint64_t vaddr, uint64_t size) {
	constexpr uint64_t kAlignment = 16;
	if (m_upload == nullptr || m_upload->Size() < size + kAlignment) {
		DropLater(m_upload);
		// Two uploads in flight before the ring has to wait on the GPU.
		m_upload = std::make_unique<StreamBuffer>(m_graphics, m_scheduler, MemoryUsage::Upload, std::bit_ceil(2 * (size + kAlignment)));
	}
	const auto [mapped, offset] = m_upload->Map(size, kAlignment);
	if (mapped == nullptr) {
		return {};
	}
	const bool read = LibKernel::Memory::TryReadSparseBacking(vaddr, mapped, size);
	m_upload->Commit();
	return read ? std::pair {m_upload->Handle(), offset} : std::pair<vk::Buffer, uint64_t> {};
}

vk::Buffer DisplaySource::Import(int fd, uint64_t bo_size) {
	const auto& device = m_graphics.device;
	struct stat st {};
	if (::fstat(fd, &st) != 0) {
		return nullptr;
	}
	if (const auto found = m_imports.find(st.st_ino); found != m_imports.end()) {
		return found->second.buffer;
	}
	vk::ExternalMemoryBufferCreateInfo external {};
	external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
	vk::BufferCreateInfo info {};
	info.pNext       = &external;
	info.size        = bo_size;
	info.usage       = vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eStorageBuffer; // the detile shader reads it
	info.sharingMode = vk::SharingMode::eExclusive;
	m_graphics.ShareWithPresentQueue(info);
	const auto created = device.createBuffer(info);
	if (created.result != vk::Result::eSuccess) {
		return nullptr;
	}
	const vk::Buffer buffer       = created.value;
	const auto       requirements = device.getBufferMemoryRequirements(buffer);
	const auto       properties   = device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, fd);
	const uint32_t   types = properties.result == vk::Result::eSuccess ? properties.value.memoryTypeBits & requirements.memoryTypeBits : 0u;
	const int        owned = types != 0 ? ::dup(fd) : -1; // the import takes ownership
	if (owned < 0) {
		device.destroyBuffer(buffer);
		LOGF("DisplaySource: cannot import a native dma-buf (memory types 0x%x)\n", types);
		return nullptr;
	}
	vk::ImportMemoryFdInfoKHR import {};
	import.handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
	import.fd         = owned;
	vk::MemoryAllocateInfo allocate {};
	allocate.pNext           = &import;
	allocate.allocationSize  = requirements.size;
	allocate.memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types));
	const auto allocated     = device.allocateMemory(allocate);
	if (allocated.result != vk::Result::eSuccess) {
		::close(owned);
		device.destroyBuffer(buffer);
		return nullptr;
	}
	const vk::DeviceMemory memory = allocated.value;
	if (device.bindBufferMemory(buffer, memory, 0) != vk::Result::eSuccess) {
		device.freeMemory(memory);
		device.destroyBuffer(buffer);
		return nullptr;
	}
	m_imports.emplace(st.st_ino, Imported {buffer, memory, bo_size});
	return buffer;
}

uint64_t DisplaySource::Forget(const std::vector<uint64_t>& inodes) {
	uint64_t bytes = 0;
	for (const uint64_t inode: inodes) {
		const auto found = m_imports.find(inode);
		if (found == m_imports.end()) {
			continue;
		}
		bytes += found->second.size;
		m_scheduler.DeferOperation([device = m_graphics.device, import = found->second] {
			device.destroyBuffer(import.buffer);
			device.freeMemory(import.memory);
		});
		m_imports.erase(found);
	}
	if (bytes != 0 && m_mirror != nullptr) {
		bytes += m_mirror->Size();
		DropLater(m_mirror);
	}
	return bytes;
}

} // namespace Libs::Graphics
