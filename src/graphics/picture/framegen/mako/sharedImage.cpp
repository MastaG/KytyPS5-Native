#include "graphics/picture/framegen/mako/sharedImage.h"

namespace Picture::FrameGen::Mako {
namespace {

int32_t DeviceLocalType(const vk::PhysicalDeviceMemoryProperties& memory, uint32_t allowed) {
	for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
		if ((allowed & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal)) {
			return static_cast<int32_t>(i);
		}
	}
	return -1;
}

} // namespace

bool SharedImage::Create(const VulkanFunctions& vk, const Libs::Graphics::GraphicContext& graphics, vk::Extent2D extent, VkFormat format, int* fd) {
	const auto                      device = static_cast<VkDevice>(graphics.device);
	VkExternalMemoryImageCreateInfo shared {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	shared.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkImageCreateInfo info {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	info.pNext         = &shared;
	info.imageType     = VK_IMAGE_TYPE_2D;
	info.format        = format;
	info.extent        = {extent.width, extent.height, 1};
	info.mipLevels     = 1;
	info.arrayLayers   = 1;
	info.samples       = VK_SAMPLE_COUNT_1_BIT;
	info.tiling        = VK_IMAGE_TILING_OPTIMAL;
	info.usage         = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vk.vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS) return false;

	VkMemoryRequirements need {};
	vk.vkGetImageMemoryRequirements(device, image, &need);
	const int32_t type = DeviceLocalType(graphics.physical_device_memory_properties, need.memoryTypeBits);
	if (type < 0) return false;
	VkMemoryDedicatedAllocateInfo own {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	own.image = image;
	VkExportMemoryAllocateInfo exported {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
	exported.pNext       = &own;
	exported.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkMemoryAllocateInfo allocate {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	allocate.pNext           = &exported;
	allocate.allocationSize  = need.size;
	allocate.memoryTypeIndex = static_cast<uint32_t>(type);
	if (vk.vkAllocateMemory(device, &allocate, nullptr, &memory) != VK_SUCCESS) return false;
	if (vk.vkBindImageMemory(device, image, memory, 0) != VK_SUCCESS) return false;

	VkImageViewCreateInfo whole {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	whole.image            = image;
	whole.viewType         = VK_IMAGE_VIEW_TYPE_2D;
	whole.format           = format;
	whole.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vk.vkCreateImageView(device, &whole, nullptr, &view) != VK_SUCCESS) return false;
	VkMemoryGetFdInfoKHR get {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
	get.memory     = memory;
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	return vk.vkGetMemoryFdKHR(device, &get, fd) == VK_SUCCESS && *fd >= 0;
}

void SharedImage::Destroy(const VulkanFunctions& vk, VkDevice device) {
	if (view != VK_NULL_HANDLE) vk.vkDestroyImageView(device, view, nullptr);
	if (image != VK_NULL_HANDLE) vk.vkDestroyImage(device, image, nullptr);
	if (memory != VK_NULL_HANDLE) vk.vkFreeMemory(device, memory, nullptr);
	*this = {};
}

} // namespace Picture::FrameGen::Mako
