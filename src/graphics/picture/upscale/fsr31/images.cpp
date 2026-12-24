#include "graphics/picture/upscale/fsr31/images.h"

namespace Picture::Upscale::Fsr31 {
namespace {

// The formats the HLX helper takes, by the T#'s number: each further one needs its own check.
VkFormat FormatOf(uint32_t number) {
	switch (number) {
		case 1: return VK_FORMAT_R8_UNORM;
		case 13: return VK_FORMAT_R16_SFLOAT;
		case 22: return VK_FORMAT_R32_SFLOAT;
		case 29: return VK_FORMAT_R16G16_SFLOAT;
		case 36: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
		case 71: return VK_FORMAT_R16G16B16A16_SFLOAT;
		default: return VK_FORMAT_UNDEFINED;
	}
}

VkImageCreateInfo InfoOf(const Images::Wanted& wanted) {
	VkImageCreateInfo info {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	info.imageType   = VK_IMAGE_TYPE_2D;
	info.format      = wanted.format;
	info.extent      = {wanted.size.w, wanted.size.h, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = VK_SAMPLE_COUNT_1_BIT;
	info.tiling      = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
	return info;
}

} // namespace

Images::~Images() {
	const auto free = [this](const Image& i) {
		if (i.image != VK_NULL_HANDLE) device_.Vk().vkDestroyImage(device_.Get(), i.image, nullptr);
		if (i.memory != VK_NULL_HANDLE) device_.Vk().vkFreeMemory(device_.Get(), i.memory, nullptr);
	};
	for (const Image& i: shared_) free(i);
	for (const Image& i: working_) free(i);
}

// With `file`: one that another device can map. RADV writes the image's descriptor into the buffer's metadata when the allocation is dedicated and
// can be exported, and the image has one plane, colour and one sample; Gpu::ImportImage makes the T# from it. Such an image gets no DCC, which
// ImportImage checks too.
bool Images::Make(const Wanted& wanted, Image* image, OwnedFd* file) {
	if (wanted.format == VK_FORMAT_UNDEFINED || wanted.size.w == 0 || wanted.size.h == 0) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"texture format\",\"format\":%u,\"size\":[%u,%u]}", wanted.number, wanted.size.w, wanted.size.h);
		return false;
	}
	const DeviceFunctions& vk       = device_.Vk();
	const VkDevice         device   = device_.Get();
	Shortage&              shortage = device_.Short();
	image->info                   = InfoOf(wanted);
	VkExternalMemoryImageCreateInfo external {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	external.handleTypes   = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkImageCreateInfo info = image->info;
	info.pNext             = file != nullptr ? &external : nullptr;
	if (!shortage.Did(vk.vkCreateImage(device, &info, nullptr, &image->image))) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"vkCreateImage\",\"format\":%u,\"size\":[%u,%u]}", wanted.number, wanted.size.w, wanted.size.h);
		return false;
	}

	VkMemoryRequirements needs {};
	vk.vkGetImageMemoryRequirements(device, image->image, &needs);
	VkMemoryDedicatedAllocateInfo dedicated {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	dedicated.image = image->image;
	VkExportMemoryAllocateInfo exported {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
	exported.pNext       = &dedicated;
	exported.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkMemoryAllocateInfo memory {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	memory.pNext           = file != nullptr ? &exported : nullptr;
	memory.allocationSize  = needs.size;
	memory.memoryTypeIndex = device_.LocalMemoryType(needs.memoryTypeBits);
	if (memory.memoryTypeIndex == UINT32_MAX || !shortage.Did(vk.vkAllocateMemory(device, &memory, nullptr, &image->memory)) ||
	    !shortage.Did(vk.vkBindImageMemory(device, image->image, image->memory, 0))) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"texture memory\",\"bytes\":%llu}", static_cast<unsigned long long>(needs.size));
		return false;
	}
	image->bytes = needs.size;
	return file == nullptr || Export(*image, file);
}

// (For RADV an "opaque" file is a DMA-BUF too: what the kernel's DRM_IOCTL_PRIME_FD_TO_HANDLE takes.)
bool Images::Export(const Image& image, OwnedFd* file) {
	VkMemoryGetFdInfoKHR info {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
	info.memory     = image.memory;
	info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	int fd          = -1;
	if (!device_.Short().Did(device_.Vk().vkGetMemoryFdKHR(device_.Get(), &info, &fd)) || fd < 0) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"vkGetMemoryFdKHR\"}");
		return false;
	}
	*file = OwnedFd(fd);
	return true;
}

bool Images::MakeShared(const Wire::WireLayout& layout, ImageFiles* files) {
	for (size_t i = 0; i < shared_.size(); i++) {
		const Wire::WireRegion& r    = layout.r[i];
		const bool              made = Make({FormatOf(r.format), r.format, {r.w, r.h}}, &shared_[i], &files->file[i]);
		files->bytes[i]              = shared_[i].bytes;
		if (!made) return false;
	}
	return true;
}

bool Images::MakeWorking(const std::array<Wanted, kWorking>& wanted) {
	for (size_t i = 0; i < working_.size(); i++) {
		if (!Make(wanted[i], &working_[i], nullptr)) return false;
	}
	return true;
}

uint64_t Images::WorkingBytes() const {
	uint64_t bytes = 0;
	for (const Image& i: working_) bytes += i.bytes;
	return bytes;
}

void Images::EnterGeneral(VkCommandBuffer command) {
	if (general_) return;
	general_ = true;
	std::array<VkImageMemoryBarrier, size_t {Wire::kRegions} + kWorking> barriers {};
	for (size_t i = 0; i < barriers.size(); i++) {
		VkImageMemoryBarrier& b = barriers[i];
		b                       = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.dstAccessMask         = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		b.oldLayout             = VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout             = VK_IMAGE_LAYOUT_GENERAL;
		b.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
		b.image                 = i < shared_.size() ? shared_[i].image : working_[i - shared_.size()].image;
		b.subresourceRange      = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	}
	device_.Vk().vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
	                                  static_cast<uint32_t>(barriers.size()), barriers.data());
}

} // namespace Picture::Upscale::Fsr31
