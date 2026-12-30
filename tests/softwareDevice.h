// A Vulkan device and pictures for tests that run the emulator's own shaders: the software driver of the build image, or any other device there is. One program
// includes it in one file: it brings the emulator's allocator along, as far as such tests use it.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

#include <dlfcn.h>
#include <malloc.h>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace SoftwareDevice {

using Libs::Graphics::GraphicContext;
using Picture::Size;

// ---- A device, with the least of Vulkan that this needs

struct Device {
	GraphicContext    g;
	vk::Instance      instance;
	vk::CommandPool   pool;
	vk::CommandBuffer command;
	vk::QueryPool     queries;
	vk::QueryPool     invocations; // one: of compute shaders; null: this queue does not count them
	float             tick_ns = 1;

	Device();
	void Run(const std::function<void(vk::CommandBuffer)>& record) {
		CHECK(command.begin(vk::CommandBufferBeginInfo {.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}) == vk::Result::eSuccess);
		record(command);
		CHECK(command.end() == vk::Result::eSuccess);
		vk::SubmitInfo submit {};
		submit.commandBufferCount = 1;
		submit.pCommandBuffers    = &command;
		CHECK(g.queue.submit(submit) == vk::Result::eSuccess && g.queue.waitIdle() == vk::Result::eSuccess);
	}
};

inline Device& TheDevice() {
	// The pictures come and go by the hundred, up to 32 MiB each: malloc keeps their memory, else the kernel clears new pages for each one.
	[[maybe_unused]] static const int kept = mallopt(M_MMAP_MAX, 0) + mallopt(M_TRIM_THRESHOLD, 1 << 30);
	static auto&                      device = *new Device; // (never taken down: the driver may be gone first)
	return device;
}

inline uint32_t MemoryType(uint32_t allowed, vk::MemoryPropertyFlags want) {
	const auto& props = TheDevice().g.physical_device_memory_properties;
	for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
		if ((allowed & (1u << i)) != 0 && (props.memoryTypes[i].propertyFlags & want) == want) return i;
	}
	CHECK(!"no such memory");
	return 0;
}

inline Device::Device() {
	void* library = ::dlopen("libvulkan.so.1", RTLD_NOW);
	CHECK(library != nullptr);
	auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;
	d.init(reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(library, "vkGetInstanceProcAddr")));
	const vk::ApplicationInfo app {.pApplicationName = "kyty_shader_tests", .apiVersion = VK_API_VERSION_1_3};
	vk::InstanceCreateInfo    info {};
	info.pApplicationInfo = &app;
	const auto made       = vk::createInstance(info);
	CHECK(made.result == vk::Result::eSuccess);
	instance = made.value;
	d.init(instance);
	const auto devices = instance.enumeratePhysicalDevices();
	CHECK(devices.result == vk::Result::eSuccess && !devices.value.empty());
	g.physical_device  = devices.value.front();
	const auto props   = g.physical_device.getProperties();
	tick_ns            = props.limits.timestampPeriod;
	std::printf("on %s\n", props.deviceName.data());
	g.physical_device_memory_properties = g.physical_device.getMemoryProperties();
	const float                          first  = 1.0f;
	uint32_t                             family = 0; // (it has compute on every driver there is)
	if (const char* v = std::getenv("KYTY_TESTS_QUEUE"); v != nullptr && std::strcmp(v, "compute") == 0) { // for a GPU: on a queue with nothing but compute
		const auto families = g.physical_device.getQueueFamilyProperties();
		const auto alone    = [](const vk::QueueFamilyProperties& f) { return (f.queueFlags & vk::QueueFlagBits::eCompute) && !(f.queueFlags & vk::QueueFlagBits::eGraphics); };
		family              = static_cast<uint32_t>(std::find_if(families.begin(), families.end(), alone) - families.begin());
		CHECK(family < families.size());
		std::printf("on its compute queue (family %u)\n", family);
	}
	const vk::DeviceQueueCreateInfo      queue {.queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &first};
	const char*                          push = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
	vk::PhysicalDeviceFeatures           features {};
	features.shaderStorageImageExtendedFormats    = VK_TRUE; // rgb10_a2
	features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
	features.pipelineStatisticsQuery              = family == 0 ? g.physical_device.getFeatures().pipelineStatisticsQuery : VK_FALSE;
	vk::PhysicalDeviceVulkan13Features more {};
	more.synchronization2 = VK_TRUE;
	vk::DeviceCreateInfo device {};
	device.pNext                   = &more;
	device.queueCreateInfoCount    = 1;
	device.pQueueCreateInfos       = &queue;
	device.enabledExtensionCount   = 1;
	device.ppEnabledExtensionNames = &push;
	device.pEnabledFeatures        = &features;
	const auto new_device          = g.physical_device.createDevice(device);
	CHECK(new_device.result == vk::Result::eSuccess);
	g.device = new_device.value;
	d.init(g.device);
	g.queue           = g.device.getQueue(family, 0);
	pool              = g.device.createCommandPool(vk::CommandPoolCreateInfo {.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer, .queueFamilyIndex = family}).value;
	command           = g.device.allocateCommandBuffers(vk::CommandBufferAllocateInfo {.commandPool = pool, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1}).value.front();
	queries           = g.device.createQueryPool(vk::QueryPoolCreateInfo {.queryType = vk::QueryType::eTimestamp, .queryCount = 16}).value;
	if (features.pipelineStatisticsQuery != VK_FALSE) {
		invocations = g.device.createQueryPool(vk::QueryPoolCreateInfo {.queryType = vk::QueryType::ePipelineStatistics, .queryCount = 1, .pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eComputeShaderInvocations}).value;
	}
}

// ---- Pictures

struct Colour {
	int r = 0, g = 0, b = 0; // in steps of the format
};
struct Pixels {
	Size                  size;
	bool                  ten = false; // 10 bits a channel, else 8
	std::vector<uint32_t> px;

	Pixels(Size s, bool ten_bit): size(s), ten(ten_bit), px(size_t {s.w} * s.h) {}
	int      Top() const { return ten ? 1023 : 255; }
	uint32_t Pack(Colour c) const { return ten ? static_cast<uint32_t>(c.r | c.g << 10 | c.b << 20) | 3u << 30u : static_cast<uint32_t>(c.r | c.g << 8 | c.b << 16) | 255u << 24u; }
	Colour   At(int x, int y) const {
        const uint32_t v = px[static_cast<size_t>(y) * size.w + static_cast<size_t>(x)];
        return ten ? Colour {static_cast<int>(v & 1023u), static_cast<int>(v >> 10u & 1023u), static_cast<int>(v >> 20u & 1023u)}
		           : Colour {static_cast<int>(v & 255u), static_cast<int>(v >> 8u & 255u), static_cast<int>(v >> 16u & 255u)};
	}
	void Set(int x, int y, Colour c) { px[static_cast<size_t>(y) * size.w + static_cast<size_t>(x)] = Pack(c); }
	bool Has(int x, int y) const { return x >= 0 && y >= 0 && x < static_cast<int>(size.w) && y < static_cast<int>(size.h); }
};

inline uint32_t Hash(uint32_t x, uint32_t y) {
	uint32_t h = x * 374761393u + y * 668265263u + 1u;
	h          = (h ^ (h >> 13u)) * 1274126177u;
	return h ^ (h >> 16u);
}
// A scene with detail of about 24 pixels, that has gone `way` pixels to the right. Its colours from `low` to `high` of 255.
inline Pixels Scene(Size size, bool ten, int way, int low = 40, int high = 170) {
	Pixels p(size, ten);
	const auto knot = [&](int x, int y, uint32_t c) { return static_cast<int>(Hash(static_cast<uint32_t>(x + 10000), static_cast<uint32_t>(y) * 3 + c) & 255u); };
	const int  w = static_cast<int>(size.w), first = (24000 - way) / 24, knots = (w - 1 - way + 24000) / 24 - first + 2;
	std::vector<std::array<int, 3>> row(static_cast<size_t>(knots)); // the knots of a row, at its place between two rows of them
	for (int y = 0; y < static_cast<int>(size.h); y++) {
		const int gy = y / 24, fy = y % 24;
		for (int k = 0; k < knots; k++) {
			for (uint32_t i = 0; i < 3; i++) row[static_cast<size_t>(k)][i] = knot(first + k, gy, i) * (24 - fy) + knot(first + k, gy + 1, i) * fy;
		}
		for (int x = 0; x < w; x++) {
			const int   sx = x - way + 24000, fx = sx % 24;
			const auto &l = row[static_cast<size_t>(sx / 24 - first)], &r = row[static_cast<size_t>(sx / 24 - first + 1)];
			int         c[3];
			for (uint32_t i = 0; i < 3; i++) c[i] = (low * 576 * 255 + (l[i] * (24 - fx) + r[i] * fx) * (high - low)) / (576 * 255) * p.Top() / 255;
			p.Set(x, y, {c[0], c[1], c[2]});
		}
	}
	return p;
}

class Image {
public:
	Image(Size size, bool ten): m_size(size) {
		auto&               d = TheDevice();
		vk::ImageCreateInfo info {};
		info.imageType   = vk::ImageType::e2D;
		info.format      = ten ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eR8G8B8A8Unorm;
		info.extent      = vk::Extent3D {size.w, size.h, 1};
		info.mipLevels   = 1;
		info.arrayLayers = 1;
		info.usage       = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
		image            = d.g.device.createImage(info).value;
		const auto needs = d.g.device.getImageMemoryRequirements(image);
		m_memory         = d.g.device.allocateMemory(vk::MemoryAllocateInfo {.allocationSize = needs.size, .memoryTypeIndex = MemoryType(needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal)}).value;
		CHECK(d.g.device.bindImageMemory(image, m_memory, 0) == vk::Result::eSuccess);
		vk::ImageViewCreateInfo v {};
		v.image            = image;
		v.viewType         = vk::ImageViewType::e2D;
		v.format           = info.format;
		v.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		view               = d.g.device.createImageView(v).value;
	}
	~Image() {
		auto& device = TheDevice().g.device;
		device.destroyImageView(view);
		device.destroyImage(image);
		device.freeMemory(m_memory);
	}
	Image(const Image&)            = delete;
	Image& operator=(const Image&) = delete;

	vk::BufferImageCopy Whole() const {
		vk::BufferImageCopy r {};
		r.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		r.imageExtent      = vk::Extent3D {m_size.w, m_size.h, 1};
		return r;
	}

	vk::Image     image;
	vk::ImageView view;

private:
	Size             m_size;
	vk::DeviceMemory m_memory;
};

struct HostBuffer {
	VkBuffer      buffer     = VK_NULL_HANDLE;
	VmaAllocation allocation = nullptr;
	void*         mapped     = nullptr;
	explicit HostBuffer(uint64_t bytes) {
		vk::BufferCreateInfo info {};
		info.size  = bytes;
		info.usage = vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eStorageBuffer;
		VmaAllocationCreateInfo how {};
		how.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo       made {};
		CHECK(vmaCreateBuffer(nullptr, reinterpret_cast<const VkBufferCreateInfo*>(&info), &how, &buffer, &allocation, &made) == VK_SUCCESS);
		mapped = made.pMappedData;
	}
	~HostBuffer() { vmaDestroyBuffer(nullptr, buffer, allocation); }
	HostBuffer(const HostBuffer&)            = delete;
	HostBuffer& operator=(const HostBuffer&) = delete;
};

inline void Everything(vk::CommandBuffer c) {
	constexpr auto    kAll = vk::PipelineStageFlagBits::eAllCommands;
	vk::MemoryBarrier b {.srcAccessMask = vk::AccessFlagBits::eMemoryWrite, .dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite};
	c.pipelineBarrier(kAll, kAll, {}, b, {}, {});
}

} // namespace SoftwareDevice

// The emulator's allocator, as far as it is used here.
extern "C" {
VkResult vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo* info, const VmaAllocationCreateInfo* how, VkBuffer* out, VmaAllocation* allocation, VmaAllocationInfo* made) {
	auto&      d      = SoftwareDevice::TheDevice().g.device;
	const auto buffer = d.createBuffer(*reinterpret_cast<const vk::BufferCreateInfo*>(info)).value;
	const auto needs  = d.getBufferMemoryRequirements(buffer);
	using P           = vk::MemoryPropertyFlagBits;
	const bool host   = (how->flags & VMA_ALLOCATION_CREATE_MAPPED_BIT) != 0;
	const auto kind   = host ? P::eHostVisible | P::eHostCoherent : vk::MemoryPropertyFlags {P::eDeviceLocal};
	const auto memory = d.allocateMemory(vk::MemoryAllocateInfo {.allocationSize = needs.size, .memoryTypeIndex = SoftwareDevice::MemoryType(needs.memoryTypeBits, kind)}).value;
	CHECK(d.bindBufferMemory(buffer, memory, 0) == vk::Result::eSuccess);
	*made             = {};
	if (host) made->pMappedData = d.mapMemory(memory, 0, VK_WHOLE_SIZE).value;
	*out              = buffer;
	*allocation       = reinterpret_cast<VmaAllocation>(static_cast<VkDeviceMemory>(memory));
	return VK_SUCCESS;
}
void vmaDestroyBuffer(VmaAllocator, VkBuffer buffer, VmaAllocation allocation) {
	auto& d = SoftwareDevice::TheDevice().g.device;
	d.destroyBuffer(buffer);
	d.freeMemory(reinterpret_cast<VkDeviceMemory>(allocation));
}
}
