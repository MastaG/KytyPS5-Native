#include "graphics/picture/framegen/mako/gpuBuffer.h"

namespace Picture::FrameGen::Mako {

bool GpuBuffer::Create(const Libs::Graphics::GraphicContext& graphics, vk::DeviceSize bytes, vk::BufferUsageFlags usage, bool host_visible, bool both_queues) {
	vk::BufferCreateInfo info {};
	info.size        = bytes;
	info.usage       = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	if (both_queues) graphics.ShareWithPresentQueue(info);
	VmaAllocationCreateInfo where {};
	where.usage = host_visible ? VMA_MEMORY_USAGE_AUTO_PREFER_HOST : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
	if (host_visible) where.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo made {};
	VkBuffer          b = VK_NULL_HANDLE;
	if (vmaCreateBuffer(graphics.allocator, reinterpret_cast<const VkBufferCreateInfo*>(&info), &where, &b, &allocation, &made) != VK_SUCCESS) {
		return false;
	}
	buffer = b;
	mapped = made.pMappedData;
	size   = bytes;
	return true;
}

void GpuBuffer::Destroy(const Libs::Graphics::GraphicContext& graphics) {
	if (buffer) vmaDestroyBuffer(graphics.allocator, static_cast<VkBuffer>(buffer), allocation);
	*this = {};
}

void PassBarrier(vk::CommandBuffer command) {
	constexpr auto    kAccess = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferWrite;
	constexpr auto    kStages = vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer;
	vk::MemoryBarrier all {};
	all.srcAccessMask = kAccess;
	all.dstAccessMask = kAccess;
	command.pipelineBarrier(kStages, kStages, {}, all, {}, {});
}

} // namespace Picture::FrameGen::Mako
