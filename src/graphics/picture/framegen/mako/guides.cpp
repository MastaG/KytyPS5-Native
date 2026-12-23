#include "graphics/picture/framegen/mako/guides.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <unistd.h>

namespace Picture::FrameGen::Mako {

bool Guides::TitleHasHudless() {
	return NativeUpscaler::FgHasHudless();
}

bool Guides::TitleDepthInverted() {
	return (NativeUpscaler::FgDepthFlags() & 1u) != 0;
}

void Guides::Drop(const NativeUpscaler::FgFrame& frame) {
	NativeUpscaler::FgRelease(frame.set);
}

bool Guides::Take(uint64_t boundary, NativeUpscaler::FgFrame* out) {
	NativeUpscaler::FgFrame f {};
	if (!NativeUpscaler::FgTake(m_last_boundary, &f, boundary)) return false;
	m_last_boundary = std::max(m_last_boundary, f.seq);
	*out            = f;
	return true;
}

void Guides::Read(const NativeUpscaler::FgFrame& frame, bool for_pair) {
	m_recorded      = frame.set;
	m_for_pair      = for_pair;
	m_last_boundary = std::max(m_last_boundary, frame.seq); // (it may have been taken by the generator before this one)
}

void Guides::Submitted(uint64_t tick) {
	if (m_recorded < 0) return;
	if (m_for_pair) {
		m_pair = m_recorded;
	} else {
		m_held.push_back({m_recorded, tick});
	}
	m_recorded = -1;
}

void Guides::NextFrame(uint64_t last_tick) {
	if (m_pair >= 0) m_held.push_back({m_pair, last_tick});
	m_pair = -1;
}

void Guides::GiveBackFirst() {
	if (!m_scheduler.IsFree(m_held.front().tick)) m_scheduler.Wait(m_held.front().tick);
	NativeUpscaler::FgRelease(m_held.front().set);
	m_held.pop_front();
}

void Guides::GiveBackDone() {
	while (!m_held.empty() && (m_held.size() > kHeld || m_scheduler.IsFree(m_held.front().tick))) GiveBackFirst();
}

void Guides::GiveBackAll() {
	while (!m_held.empty()) GiveBackFirst();
	if (m_recorded >= 0) NativeUpscaler::FgRelease(m_recorded);
	if (m_pair >= 0) NativeUpscaler::FgRelease(m_pair);
	m_recorded = m_pair = -1;
}

vk::Buffer Guides::Refresh(uint64_t last_tick, std::string* why) {
	uint64_t  size = 0, generation = 0;
	const int fd = NativeUpscaler::FgBufferFd(&size, &generation);
	if (fd < 0) return nullptr;
	if (m_buffer && generation == m_generation) {
		::close(fd);
		return m_buffer;
	}
	if (!m_graphics.dma_buf_import_enabled) {
		::close(fd);
		*why = "the Vulkan device cannot import the guide buffer (DMA-BUF)";
		return nullptr;
	}
	if (last_tick != 0) m_scheduler.Wait(last_tick);
	DestroyBuffer();
	if (!Import(fd, size, why)) return nullptr;
	m_generation = generation;
	std::fprintf(stderr, "[MAKO FG] Kyty's runtime: guide buffer imported (%llu MiB)\n", static_cast<unsigned long long>(size >> 20u));
	return m_buffer;
}

// `fd` is used up, whatever comes of it.
vk::Buffer Guides::Import(int fd, uint64_t size, std::string* why) {
	vk::ExternalMemoryBufferCreateInfo shared {};
	shared.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
	vk::BufferCreateInfo info {};
	info.pNext        = &shared;
	info.size         = size;
	info.usage        = vk::BufferUsageFlagBits::eStorageBuffer;
	info.sharingMode  = vk::SharingMode::eExclusive;
	const auto buffer = m_graphics.device.createBuffer(info);
	if (buffer.result != vk::Result::eSuccess) {
		::close(fd);
		*why = "guide buffer import";
		return nullptr;
	}
	const auto     need  = m_graphics.device.getBufferMemoryRequirements(buffer.value);
	const auto     props = m_graphics.device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, fd);
	const uint32_t types = props.result == vk::Result::eSuccess ? props.value.memoryTypeBits & need.memoryTypeBits : 0u;
	if (types == 0) {
		::close(fd);
		m_graphics.device.destroyBuffer(buffer.value);
		*why = "guide buffer import";
		return nullptr;
	}
	vk::ImportMemoryFdInfoKHR import {};
	import.handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
	import.fd         = fd; // the memory's once it is made
	vk::MemoryAllocateInfo allocate {};
	allocate.pNext           = &import;
	allocate.allocationSize  = need.size;
	allocate.memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types));
	const auto memory        = m_graphics.device.allocateMemory(allocate);
	if (memory.result != vk::Result::eSuccess) {
		::close(fd);
		m_graphics.device.destroyBuffer(buffer.value);
		*why = "guide buffer memory";
		return nullptr;
	}
	if (m_graphics.device.bindBufferMemory(buffer.value, memory.value, 0) != vk::Result::eSuccess) {
		m_graphics.device.freeMemory(memory.value);
		m_graphics.device.destroyBuffer(buffer.value);
		*why = "guide buffer bind";
		return nullptr;
	}
	m_memory = memory.value;
	return m_buffer = buffer.value;
}

void Guides::DestroyBuffer() {
	if (m_buffer) m_graphics.device.destroyBuffer(m_buffer);
	if (m_memory) m_graphics.device.freeMemory(m_memory);
	m_buffer = nullptr;
	m_memory = nullptr;
}

} // namespace Picture::FrameGen::Mako
