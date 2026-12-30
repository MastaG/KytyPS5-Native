// In PyroWave's place for link_host_tests: a library with the same calls, as far as Kyty makes them, and a Vulkan device of its own, on which it reads the shared picture
// back. PyroWave's coder does not run on a device made of software. What it "codes" are the picture's pixels at every eighth place (or farther apart, when the bytes do not
// suffice), in packets that say where they belong.
#include "LinkStandInCodec.h"

#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fcntl.h>
#include <pyrowave/pyrowave.h>
#include <unistd.h>
#include <vector>

#define EXPORTED extern "C" __attribute__((visibility("default")))

struct pyrowave_device_opaque {
	vk::detail::DynamicLoader       loader;
	vk::detail::DispatchLoaderDynamic d;
	VkInstance       instance = VK_NULL_HANDLE;
	VkPhysicalDevice card     = VK_NULL_HANDLE;
	VkDevice         device   = VK_NULL_HANDLE;
	VkQueue          queue    = VK_NULL_HANDLE;
	VkCommandPool    pool     = VK_NULL_HANDLE;
	VkCommandBuffer  command  = VK_NULL_HANDLE;
	VkFence          fence    = VK_NULL_HANDLE;
	int              users    = 0; // images and coders

	uint32_t Type(uint32_t bits, VkMemoryPropertyFlags want) const {
		VkPhysicalDeviceMemoryProperties memory;
		d.vkGetPhysicalDeviceMemoryProperties(card, &memory);
		for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
			if ((bits >> i & 1u) != 0 && (memory.memoryTypes[i].propertyFlags & want) == want) {
				return i;
			}
		}
		return UINT32_MAX;
	}
};

struct pyrowave_image_opaque {
	pyrowave_device device = nullptr;
	VkImage         image  = VK_NULL_HANDLE;
	VkDeviceMemory  memory = VK_NULL_HANDLE;
	uint32_t        width = 0, height = 0;
	VkFormat        format = VK_FORMAT_UNDEFINED;
};

struct pyrowave_encoder_opaque {
	pyrowave_device             device = nullptr;
	uint32_t                    width = 0, height = 0;
	VkBuffer                    buffer = VK_NULL_HANDLE;
	VkDeviceMemory              memory = VK_NULL_HANDLE;
	const uint8_t*              pixels = nullptr;
	uint32_t                    step   = 8;
	bool                        full   = false;
	std::vector<StandIn::Place> places; // one for each packet
	size_t                      boundary = 0;
	VkFormat                    plane    = VK_FORMAT_UNDEFINED;
	bool                        hdr      = false; // as it was told with the picture
};

EXPORTED int pyrowave_stand_in = 1;
// It has memory for pictures of so many pixels (a test), and in 4:4:4 of half as many.
EXPORTED uint64_t pyrowave_stand_in_room = UINT64_MAX;
// Says no to a picture: 1: before it has taken the descriptor, 2: after that, 3: as 1, to one with 10 bits a colour alone.
EXPORTED std::atomic<int> pyrowave_stand_in_refuses {0};
EXPORTED std::atomic<int> pyrowave_stand_in_opened {-1}; // then: a file that has got the descriptor's number, as another thread's might
// Cannot code in 4:4:4 after all, as when there is no memory for what PyroWave takes with the first picture.
EXPORTED std::atomic<bool> pyrowave_stand_in_fails_full {false};
// The same with 10 bits a colour in SDR.
EXPORTED std::atomic<bool> pyrowave_stand_in_fails_fine {false};
// So many encoders were made.
EXPORTED std::atomic<int> pyrowave_stand_in_encoders {0};
EXPORTED std::atomic<int> pyrowave_stand_in_full {0}; // coders for 4:4:4 that there are
// And takes so long for each picture, as when the GPU does not get on.
EXPORTED std::atomic<uint32_t> pyrowave_stand_in_takes_ms {0};

EXPORTED pyrowave_result pyrowave_create_default_device(pyrowave_device* out) {
	auto* v = new pyrowave_device_opaque;
	v->d.init(v->loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
	VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo instance {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	instance.pApplicationInfo = &app;
	uint32_t one              = 1;
	if (v->d.vkCreateInstance(&instance, nullptr, &v->instance) != VK_SUCCESS) {
		return PYROWAVE_ERROR_NO_VULKAN;
	}
	v->d.init(vk::Instance(v->instance));
	(void)v->d.vkEnumeratePhysicalDevices(v->instance, &one, &v->card);
	const float             priority = 1.0f;
	const char*             wanted[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME};
	VkDeviceQueueCreateInfo queue {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	queue.queueCount       = 1;
	queue.pQueuePriorities = &priority;
	VkDeviceCreateInfo create {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	create.queueCreateInfoCount    = 1;
	create.pQueueCreateInfos       = &queue;
	create.enabledExtensionCount   = 1;
	create.ppEnabledExtensionNames = wanted;
	if (v->d.vkCreateDevice(v->card, &create, nullptr, &v->device) != VK_SUCCESS) {
		return PYROWAVE_ERROR_GENERIC;
	}
	v->d.init(vk::Device(v->device));
	v->d.vkGetDeviceQueue(v->device, 0, 0, &v->queue);
	VkCommandPoolCreateInfo pool {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	(void)v->d.vkCreateCommandPool(v->device, &pool, nullptr, &v->pool);
	VkCommandBufferAllocateInfo command {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, v->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
	(void)v->d.vkAllocateCommandBuffers(v->device, &command, &v->command);
	const VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	(void)v->d.vkCreateFence(v->device, &fence, nullptr, &v->fence);
	*out = v;
	return PYROWAVE_SUCCESS;
}

EXPORTED pyrowave_result pyrowave_device_set_queue_type(pyrowave_device, VkQueueFlagBits) { return PYROWAVE_SUCCESS; }

EXPORTED void pyrowave_device_destroy(pyrowave_device v) {
	if (v->users != 0) { // (the real one wants that, too)
		std::abort();
	}
	v->d.vkDestroyFence(v->device, v->fence, nullptr);
	v->d.vkDestroyCommandPool(v->device, v->pool, nullptr);
	v->d.vkDestroyDevice(v->device, nullptr);
	v->d.vkDestroyInstance(v->instance, nullptr);
	delete v;
}

EXPORTED pyrowave_result pyrowave_image_create(const pyrowave_image_create_info* info, pyrowave_image* out) {
	auto* const                     v = info->device;
	VkExternalMemoryImageCreateInfo external {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
	VkImageCreateInfo               create = *info->image_create_info;
	create.pNext                           = &external;
	auto* image                            = new pyrowave_image_opaque {v, VK_NULL_HANDLE, VK_NULL_HANDLE, create.extent.width, create.extent.height, create.format};
	const int fd                           = static_cast<int>(info->external_handle);
	if (pyrowave_stand_in_refuses == 1 || (pyrowave_stand_in_refuses == 3 && create.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) || v->d.vkCreateImage(v->device, &create, nullptr, &image->image) != VK_SUCCESS) {
		delete image; // (the descriptor is the caller's still)
		return PYROWAVE_ERROR_FAILED_EXTERNAL_HANDLE;
	}
	VkMemoryRequirements need;
	v->d.vkGetImageMemoryRequirements(v->device, image->image, &need);
	const VkImportMemoryFdInfoKHR import {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd};
	const VkMemoryAllocateInfo    allocate {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, need.size, v->Type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
	if (v->d.vkAllocateMemory(v->device, &allocate, nullptr, &image->memory) != VK_SUCCESS || v->d.vkBindImageMemory(v->device, image->image, image->memory, 0) != VK_SUCCESS) {
		return PYROWAVE_ERROR_FAILED_EXTERNAL_HANDLE;
	}
	if (pyrowave_stand_in_refuses == 2) {
		v->d.vkDestroyImage(v->device, image->image, nullptr);
		v->d.vkFreeMemory(v->device, image->memory, nullptr);
		delete image;
		pyrowave_stand_in_opened = open("/dev/null", O_RDONLY | O_CLOEXEC);
		return PYROWAVE_ERROR_FAILED_EXTERNAL_HANDLE;
	}
	v->users++;
	*out = image;
	return PYROWAVE_SUCCESS;
}

EXPORTED pyrowave_result pyrowave_image_get_image_view(pyrowave_image image, VkImageAspectFlagBits, VkImageUsageFlagBits, pyrowave_image_view* view) {
	view->image  = image->image;
	view->width  = image->width;
	view->height = image->height;
	return PYROWAVE_SUCCESS;
}

EXPORTED void pyrowave_image_destroy(pyrowave_image image) {
	const auto* v = image->device;
	v->d.vkDestroyImage(v->device, image->image, nullptr);
	v->d.vkFreeMemory(v->device, image->memory, nullptr);
	image->device->users--;
	delete image;
}

EXPORTED pyrowave_result pyrowave_encoder_create(const pyrowave_encoder_create_info* info, pyrowave_encoder* out) {
	const bool full = info->chroma == PYROWAVE_CHROMA_SUBSAMPLING_444;
	if (static_cast<uint64_t>(info->width) * static_cast<uint64_t>(info->height) * (full ? 2 : 1) > pyrowave_stand_in_room) {
		return PYROWAVE_ERROR_GENERIC;
	}
	auto* const v = info->device;
	auto*       e = new pyrowave_encoder_opaque;
	e->device     = v;
	e->full       = full;
	e->width      = static_cast<uint32_t>(info->width);
	e->height     = static_cast<uint32_t>(info->height);
	VkBufferCreateInfo create {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	create.size  = VkDeviceSize {e->width} * e->height * 4;
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	VkMemoryRequirements need;
	void*                mapped = nullptr;
	(void)v->d.vkCreateBuffer(v->device, &create, nullptr, &e->buffer);
	v->d.vkGetBufferMemoryRequirements(v->device, e->buffer, &need);
	const VkMemoryAllocateInfo allocate {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
	                                     v->Type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
	if (info->width % 2 != 0 || info->height % 2 != 0 || v->d.vkAllocateMemory(v->device, &allocate, nullptr, &e->memory) != VK_SUCCESS) {
		return PYROWAVE_ERROR_INVALID_ARGUMENT;
	}
	(void)v->d.vkBindBufferMemory(v->device, e->buffer, e->memory, 0);
	(void)v->d.vkMapMemory(v->device, e->memory, 0, VK_WHOLE_SIZE, 0, &mapped);
	e->pixels = static_cast<const uint8_t*>(mapped);
	v->users++;
	pyrowave_stand_in_encoders++;
	pyrowave_stand_in_full += full ? 1 : 0;
	*out = e;
	return PYROWAVE_SUCCESS;
}

EXPORTED void pyrowave_encoder_destroy(pyrowave_encoder e) {
	const auto* v = e->device;
	pyrowave_stand_in_full -= e->full ? 1 : 0;
	v->d.vkDestroyBuffer(v->device, e->buffer, nullptr);
	v->d.vkFreeMemory(v->device, e->memory, nullptr);
	e->device->users--;
	delete e;
}

EXPORTED pyrowave_result pyrowave_encoder_encode_gpu_scaled(pyrowave_encoder e, const pyrowave_gpu_sync_operation* acquire, const pyrowave_gpu_sync_operation*,
                                                            const pyrowave_scaled_encode_info* info, const pyrowave_rate_control* rate) {
	const auto* v = e->device;
	usleep(pyrowave_stand_in_takes_ms * 1000);
	if (e->full && pyrowave_stand_in_fails_full) {
		return PYROWAVE_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	if (info->view.width != e->width || info->view.height != e->height || acquire->num_images != 1 || acquire->images[0].image->image != info->view.image) {
		return PYROWAVE_ERROR_INVALID_ARGUMENT;
	}
	// It would code anything. What it is told has to be what is in the image, and one coder keeps to the planes of its first picture.
	const bool wide  = acquire->images[0].image->format == VK_FORMAT_A2B10G10R10_UNORM_PACK32; // HDR, or SDR with 10 bits a colour
	const auto space = info->input_color_space;
	const auto plane = wide ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
	if (wide && space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && pyrowave_stand_in_fails_fine) {
		return PYROWAVE_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	if ((space != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && (!wide || space != VK_COLOR_SPACE_HDR10_ST2084_EXT)) || info->output_color_space != space || info->intermediate_plane_format != plane || (e->plane != VK_FORMAT_UNDEFINED && e->plane != plane)) {
		return PYROWAVE_ERROR_INVALID_ARGUMENT;
	}
	e->plane = plane;
	e->hdr   = space == VK_COLOR_SPACE_HDR10_ST2084_EXT; // (the image does not say it: the app's end compares it with what the picture's facts say)
	const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
	(void)v->d.vkBeginCommandBuffer(v->command, &begin);
	VkImageMemoryBarrier take {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	take.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
	take.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
	take.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
	take.srcQueueFamilyIndex = acquire->images[0].queue_family_index;
	take.dstQueueFamilyIndex = 0;
	take.image               = info->view.image;
	take.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	v->d.vkCmdPipelineBarrier(v->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &take);
	VkBufferImageCopy copy {};
	copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	copy.imageExtent      = {e->width, e->height, 1};
	v->d.vkCmdCopyImageToBuffer(v->command, info->view.image, VK_IMAGE_LAYOUT_GENERAL, e->buffer, 1, &copy);
	(void)v->d.vkEndCommandBuffer(v->command);
	VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	submit.commandBufferCount = 1;
	submit.pCommandBuffers    = &v->command;
	(void)v->d.vkResetFences(v->device, 1, &v->fence);
	if (v->d.vkQueueSubmit(v->queue, 1, &submit, v->fence) != VK_SUCCESS || v->d.vkWaitForFences(v->device, 1, &v->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
		return PYROWAVE_ERROR_GENERIC;
	}
	for (e->step = 8; StandIn::Count(e->width, e->height, e->step) * 4 * 11 / 10 + 2000 > rate->maximum_bitstream_size; e->step *= 2) { // (with the packets' heads)
	}
	return PYROWAVE_SUCCESS;
}

EXPORTED pyrowave_result pyrowave_encoder_compute_num_packets(pyrowave_encoder e, size_t boundary, size_t* count) {
	const auto all = StandIn::Count(e->width, e->height, e->step);
	e->places.clear();
	e->boundary = boundary;
	for (uint32_t first = 0; first < all;) {
		// (the first one is larger than was asked for, as PyroWave makes a few)
		const size_t   bytes = first == 0 ? boundary * 2 + 100 : boundary;
		const uint32_t some  = std::min(static_cast<uint32_t>((bytes - sizeof(StandIn::Place)) / 4), all - first);
		e->places.push_back({StandIn::MAGIC, first, some, (e->full ? 1u : 0u) | (e->hdr ? 2u : 0u), e->step});
		first += some;
	}
	*count = e->places.size();
	return PYROWAVE_SUCCESS;
}

EXPORTED pyrowave_result pyrowave_encoder_compute_num_critical_packets(pyrowave_encoder e, int, size_t boundary, size_t, size_t* count) {
	*count = boundary == e->boundary ? std::max<size_t>(e->places.size() / 12, 1) : 0;
	return PYROWAVE_SUCCESS;
}

EXPORTED pyrowave_result pyrowave_encoder_packetize(pyrowave_encoder e, pyrowave_packet* packets, size_t boundary, size_t* count, void* bits, size_t size) {
	if (boundary != e->boundary || *count < e->places.size()) {
		return PYROWAVE_ERROR_INVALID_ARGUMENT;
	}
	size_t         at     = 0;
	auto* const    out    = static_cast<uint8_t*>(bits);
	const uint32_t across = (e->width + e->step - 1) / e->step;
	for (size_t i = 0; i < e->places.size(); i++) {
		const auto& place = e->places[i];
		const auto  bytes = sizeof(place) + size_t {place.count} * 4;
		if (at + bytes > size) {
			return PYROWAVE_ERROR_INVALID_ARGUMENT;
		}
		packets[i] = {at, bytes};
		std::memcpy(out + at, &place, sizeof(place));
		for (uint32_t k = 0; k < place.count; k++) {
			const uint32_t n = place.first + k, x = std::min(n % across * e->step + e->step / 2, e->width - 1), y = std::min(n / across * e->step + e->step / 2, e->height - 1);
			std::memcpy(out + at + sizeof(place) + size_t {k} * 4, e->pixels + (size_t {y} * e->width + x) * 4, 4);
		}
		at += bytes;
	}
	*count = e->places.size();
	return PYROWAVE_SUCCESS;
}
