#include "generators/fakeVulkan.h"

#include "picture/check.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace FakeVulkan {
namespace {

struct Object {
	const char* kind   = "";
	uint64_t    bytes  = 0;     // of memory
	uint64_t    needs  = 0;     // an image or a buffer whose memory is allocated apart
	bool        lent   = false; // the presenter's
	VkExtent3D  extent = {};
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkFormat          format = VK_FORMAT_UNDEFINED; // (undefined: any view is right)
	VkImageUsageFlags usage  = ~0u;
	VkImage           seen   = VK_NULL_HANDLE; // a view's image
	bool              linear = false;          // a sampler's filter

	std::unique_ptr<std::vector<char>> mapped;
};
struct BoundImage {
	VkDescriptorType      type;
	VkDescriptorImageInfo info;
};
using BoundImages = std::map<std::pair<uint32_t, uint32_t>, BoundImage>; // by binding and element
struct Device {
	std::map<uint64_t, Object> objects;
	std::map<uint64_t, BoundImages> sets;
	std::vector<uint64_t>      bound; // the sets the next dispatch uses
	uint64_t                   next  = 0x1000;
	long                       calls = 0, fail_at = 0, last_image = 0;
	long                       then_at = 0;
	std::function<void()>      then;
	int                        fills = 0, half_shaders = 0;
	bool                       half  = false;
	bool                       own_queue = false; // HasOwnQueue
	int                        own_queue_waits = 0;
	int                        usage_view_to_fail = 0; // FailUsageView
	std::vector<uint8_t>       constants;
	std::vector<Push>          pushes;
	std::vector<bool>          scaled;
	std::vector<std::string>   broken;
};
Device g;
const auto kOwnQueue = reinterpret_cast<VkQueue>(0x14);

struct SharedTimeline {
	std::atomic<uint64_t> value {0}, awaited {0};
	std::atomic<bool>     looked_at {false};
	std::mutex            mutex;  // of a signal
	std::vector<uint64_t> behind; // what submissions signal that come after one that waits
};
SharedTimeline g_timeline;

void NewTimeline() {
	std::lock_guard lock(g_timeline.mutex);
	g_timeline.value = g_timeline.awaited = 0;
	g_timeline.behind.clear();
}
void Reach(uint64_t value) {
	CHECK(value > g_timeline.value.exchange(value)); // a timeline only goes up
}

template <class T>
uint64_t Id(T handle) {
	return reinterpret_cast<uint64_t>(handle);
}
__attribute__((format(printf, 1, 2))) void Break(const char* format, ...) {
	char         text[300];
	std::va_list args;
	va_start(args, format);
	std::vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	g.broken.emplace_back(text);
}
bool Fails() {
	if (++g.calls == g.then_at) std::exchange(g.then, nullptr)();
	return g.calls == g.fail_at;
}
template <class T>
VkResult Make(const char* kind, T* out, Object object = {}) {
	if (Fails()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	object.kind = kind;
	if (std::strcmp(kind, "Image") == 0) g.last_image = g.calls;
	*out        = reinterpret_cast<T>(g.next += 0x10);
	g.objects.emplace(g.next, std::move(object));
	return VK_SUCCESS;
}
template <class T>
void Destroy(const char* kind, T handle) {
	if (handle == VK_NULL_HANDLE) return;
	const auto it = g.objects.find(Id(handle));
	if (it == g.objects.end() || std::strcmp(it->second.kind, kind) != 0) return Break("destroyed twice, or never made: a %s", kind);
	g.objects.erase(it);
}
template <class T>
Object* Find(const char* kind, T handle) {
	const auto it = g.objects.find(Id(handle));
	if (it != g.objects.end() && std::strcmp(it->second.kind, kind) == 0) return &it->second;
	Break("used after its end, or never made: a %s", kind);
	return nullptr;
}

uint64_t PixelBytes(VkFormat format) {
	switch (format) {
		case VK_FORMAT_R8_UNORM:
		case VK_FORMAT_R8_UINT: return 1;
		case VK_FORMAT_R8G8_UNORM:
		case VK_FORMAT_R16_SFLOAT: return 2;
		case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
		default: return 4;
	}
}
// As the board's driver does it for large images: blocks of 64 KiB, square or twice as wide as high; the levels that fit into a quarter of one
// share one. (For small ones it takes less.)
uint64_t ImageBytes(const VkImageCreateInfo& info) {
	uint32_t w = 256, h = 256;
	for (uint64_t bytes = PixelBytes(info.format); bytes > 1; bytes /= 2) (w == h ? h : w) /= 2;
	uint64_t blocks = 0;
	for (uint32_t mip = 0; mip < info.mipLevels; mip++) {
		const uint32_t level_w = std::max(info.extent.width >> mip, 1u), level_h = std::max(info.extent.height >> mip, 1u);
		blocks += static_cast<uint64_t>((level_w + w - 1) / w) * ((level_h + h - 1) / h);
		if (mip > 0 && level_w <= w / 2 && level_h <= h / 2) break;
	}
	return blocks << 16u;
}

Object Describe(const VkImageCreateInfo& info) {
	Object o;
	o.extent = info.extent;
	o.format = (info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 ? VK_FORMAT_UNDEFINED : info.format;
	o.usage  = info.usage;
	return o;
}

#define MAKER(NAME, INFO, TYPE)                                                                                                        \
	VkResult Create##NAME(VkDevice, const INFO*, const VkAllocationCallbacks*, TYPE* out) { return Make(#NAME, out); }                 \
	void     Destroy##NAME(VkDevice, TYPE handle, const VkAllocationCallbacks*) { Destroy(#NAME, handle); }
VkResult CreateImageView(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* out) {
	bool fails = false;
	if (const Object* image = Find("Image", info->image); image != nullptr) {
		const auto* only = static_cast<const VkImageViewUsageCreateInfo*>(info->pNext);
		if (only != nullptr && only->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO && (only->usage & ~image->usage) != 0) {
			Break("a view for usage 0x%x of an image made for 0x%x", only->usage, image->usage);
		}
		fails = only != nullptr && g.usage_view_to_fail > 0 && --g.usage_view_to_fail == 0;
		if (image->format != VK_FORMAT_UNDEFINED && image->format != info->format) Break("a view in format %d of an image in %d", info->format, image->format);
	}
	Object o;
	o.seen = info->image;
	if (fails) return VK_ERROR_OUT_OF_HOST_MEMORY;
	return Make("ImageView", out, std::move(o));
}
void DestroyImageView(VkDevice, VkImageView handle, const VkAllocationCallbacks*) {
	Destroy("ImageView", handle);
}
VkResult CreateSampler(VkDevice, const VkSamplerCreateInfo* info, const VkAllocationCallbacks*, VkSampler* out) {
	Object o;
	o.linear = info->magFilter == VK_FILTER_LINEAR && info->minFilter == VK_FILTER_LINEAR;
	return Make("Sampler", out, std::move(o));
}
void DestroySampler(VkDevice, VkSampler handle, const VkAllocationCallbacks*) {
	Destroy("Sampler", handle);
}
VkResult CreateShaderModule(VkDevice, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*, VkShaderModule* out) {
	const auto word = [&](size_t i) { return info->pCode[i]; };
	for (size_t i = 5, n = info->codeSize / 4; i < n && (word(i) & 0xffffu) == 17; i += word(i) >> 16u) { // OpCapability, all at its start
		if (word(i + 1) != 9) continue;                                                                    // Float16
		g.half_shaders++;
		if (!g.half) Break("a shader with 16-bit floats on a device without");
	}
	return Make("ShaderModule", out);
}
void DestroyShaderModule(VkDevice, VkShaderModule module, const VkAllocationCallbacks*) {
	Destroy("ShaderModule", module);
}
MAKER(DescriptorSetLayout, VkDescriptorSetLayoutCreateInfo, VkDescriptorSetLayout)
MAKER(PipelineLayout, VkPipelineLayoutCreateInfo, VkPipelineLayout)
MAKER(DescriptorPool, VkDescriptorPoolCreateInfo, VkDescriptorPool)
#undef MAKER

VkResult CreateComputePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline* out) {
	*out = VK_NULL_HANDLE;
	return Make("Pipeline", out);
}
void DestroyPipeline(VkDevice, VkPipeline handle, const VkAllocationCallbacks*) {
	Destroy("Pipeline", handle);
}
void OfBothQueues(const char* what, VkSharingMode mode) {
	if (g.own_queue && mode != VK_SHARING_MODE_CONCURRENT) Break("%s made for one queue", what);
}
VkResult CreateImage(VkDevice, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* out) {
	OfBothQueues("an image", info->sharingMode);
	Object o = Describe(*info);
	o.needs  = ImageBytes(*info);
	if (info->pNext != nullptr) o.layout = VK_IMAGE_LAYOUT_GENERAL; // (shared with MAKO FG's program, which brings it there when its context opens)
	return Make("Image", out, std::move(o));
}
void DestroyImage(VkDevice, VkImage handle, const VkAllocationCallbacks*) {
	Destroy("Image", handle);
}
VkResult CreateBuffer(VkDevice, const VkBufferCreateInfo* info, const VkAllocationCallbacks*, VkBuffer* out) {
	OfBothQueues("a buffer", info->sharingMode);
	Object o;
	o.needs = info->size;
	return Make("Buffer", out, std::move(o));
}
void DestroyBuffer(VkDevice, VkBuffer handle, const VkAllocationCallbacks*) {
	Destroy("Buffer", handle);
}
void GetImageMemoryRequirements(VkDevice, VkImage image, VkMemoryRequirements* out) {
	const Object* o = Find("Image", image);
	*out            = {o != nullptr ? o->needs : 0, 0x10000, 0x3};
}
void GetBufferMemoryRequirements(VkDevice, VkBuffer buffer, VkMemoryRequirements* out) {
	const Object* o = Find("Buffer", buffer);
	*out            = {o != nullptr ? o->needs : 0, 256, 0x3};
}
VkResult GetMemoryFdPropertiesKHR(VkDevice, VkExternalMemoryHandleTypeFlagBits, int, VkMemoryFdPropertiesKHR* out) {
	if (Fails()) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
	out->memoryTypeBits = 0x3;
	return VK_SUCCESS;
}
VkResult AllocateMemory(VkDevice, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*, VkDeviceMemory* out) {
	const auto* import = static_cast<const VkImportMemoryFdInfoKHR*>(info->pNext);
	if (import != nullptr && import->sType != VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR) import = nullptr;
	Object      o;
	o.bytes = import != nullptr ? 0 : info->allocationSize; // (an import has its memory from elsewhere)
	const VkResult r = Make("Memory", out, std::move(o));
	if (r == VK_SUCCESS && import != nullptr) ::close(import->fd);
	return r;
}
void FreeMemory(VkDevice, VkDeviceMemory handle, const VkAllocationCallbacks*) {
	Destroy("Memory", handle);
}
VkResult GiveFile(int* fd) {
	if (Fails()) return VK_ERROR_TOO_MANY_OBJECTS;
	*fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
	return VK_SUCCESS;
}
VkResult GetMemoryFdKHR(VkDevice, const VkMemoryGetFdInfoKHR*, int* fd) {
	return GiveFile(fd);
}
VkResult BindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) {
	return Fails() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
VkResult BindImageMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) {
	return Fails() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
VkResult MapMemory(VkDevice, VkDeviceMemory memory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** out) {
	if (Fails()) return VK_ERROR_MEMORY_MAP_FAILED;
	Object* o = Find("Memory", memory);
	if (o == nullptr) return VK_ERROR_MEMORY_MAP_FAILED;
	if (o->mapped == nullptr) o->mapped = std::make_unique<std::vector<char>>();
	o->mapped->resize(o->bytes);
	*out = o->mapped->data();
	return VK_SUCCESS;
}
void     UnmapMemory(VkDevice, VkDeviceMemory) {}
VkResult AllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* out) {
	if (Fails()) return VK_ERROR_OUT_OF_POOL_MEMORY;
	for (uint32_t i = 0; i < info->descriptorSetCount; i++) out[i] = reinterpret_cast<VkDescriptorSet>(g.next += 0x10);
	return VK_SUCCESS;
}
VkResult FreeDescriptorSets(VkDevice, VkDescriptorPool, uint32_t, const VkDescriptorSet*) {
	return VK_SUCCESS;
}
void UpdateDescriptorSets(VkDevice, uint32_t n, const VkWriteDescriptorSet* writes, uint32_t, const VkCopyDescriptorSet*) {
	for (uint32_t i = 0; i < n; i++) {
		const auto& w     = writes[i];
		const bool  image = w.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || w.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
		                   w.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		if (!image || w.pImageInfo == nullptr) continue;
		for (uint32_t k = 0; k < w.descriptorCount; k++) g.sets[Id(w.dstSet)][{w.dstBinding, w.dstArrayElement + k}] = {w.descriptorType, w.pImageInfo[k]};
	}
}
VkResult QueueWaitIdle(VkQueue queue) {
	g.own_queue_waits += queue == kOwnQueue ? 1 : 0;
	return VK_SUCCESS;
}

// ---- The shared timeline
VkResult CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* out) {
	NewTimeline();
	return Make("Semaphore", out);
}
void DestroySemaphore(VkDevice, VkSemaphore handle, const VkAllocationCallbacks*) {
	if (!FakeVulkan::AllSignalled()) Break("a semaphore destroyed that a submission waits for");
	Destroy("Semaphore", handle);
}
VkResult GetSemaphoreFdKHR(VkDevice, const VkSemaphoreGetFdInfoKHR*, int* fd) {
	return GiveFile(fd);
}
VkResult GetSemaphoreCounterValue(VkDevice, VkSemaphore, uint64_t* out) {
	*out                 = g_timeline.value;
	g_timeline.looked_at = true;
	return VK_SUCCESS;
}
VkResult SignalSemaphore(VkDevice, const VkSemaphoreSignalInfo* info) {
	FakeVulkan::Signal(info->value);
	return VK_SUCCESS;
}
VkResult WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* info, uint64_t) {
	return g_timeline.value >= info->pValues[0] ? VK_SUCCESS : VK_TIMEOUT;
}

// ---- Commands
void Move(VkImage image, VkImageLayout from, VkImageLayout to) {
	Object* o = Find("Image", image);
	if (o == nullptr) return;
	if (from != VK_IMAGE_LAYOUT_UNDEFINED && from != o->layout) Break("barrier from layout %d, the image is in %d", from, o->layout);
	o->layout = to;
}
void Stages(VkPipelineStageFlags2 before, VkPipelineStageFlags2 after) { // (the old flags have the same bits)
	constexpr VkPipelineStageFlags2 kCompute = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
	                                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	const auto odd = (before | after) & ~kCompute;
	if (g.own_queue && odd != 0) Break("a barrier with stages 0x%llx on a compute queue", static_cast<unsigned long long>(odd));
}
void CmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags before, VkPipelineStageFlags after, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                        const VkBufferMemoryBarrier*, uint32_t n, const VkImageMemoryBarrier* images) {
	Stages(before, after);
	for (uint32_t i = 0; i < n; i++) Move(images[i].image, images[i].oldLayout, images[i].newLayout);
}
void CmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* d) {
	for (uint32_t i = 0; i < d->bufferMemoryBarrierCount; i++) Stages(d->pBufferMemoryBarriers[i].srcStageMask, d->pBufferMemoryBarriers[i].dstStageMask);
	for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) {
		Stages(d->pImageMemoryBarriers[i].srcStageMask, d->pImageMemoryBarriers[i].dstStageMask);
		Move(d->pImageMemoryBarriers[i].image, d->pImageMemoryBarriers[i].oldLayout, d->pImageMemoryBarriers[i].newLayout);
	}
}
void Use(const char* what, VkImage image, VkImageLayout layout, uint32_t w, uint32_t h) {
	const Object* o = Find("Image", image);
	if (o == nullptr) return;
	if (w == 0 || h == 0) Break("%s of %ux%u", what, w, h);
	if (o->layout != layout) Break("%s in layout %d, the image is in %d", what, layout, o->layout);
	if (w > o->extent.width || h > o->extent.height) Break("%s of %ux%u, the image has %ux%u", what, w, h, o->extent.width, o->extent.height);
}
void CmdCopyBufferToImage(VkCommandBuffer, VkBuffer, VkImage image, VkImageLayout layout, uint32_t, const VkBufferImageCopy* r) {
	Use("copy to an image", image, layout, r->imageExtent.width, r->imageExtent.height);
}
void CmdCopyImageToBuffer(VkCommandBuffer, VkImage image, VkImageLayout layout, VkBuffer, uint32_t, const VkBufferImageCopy* r) {
	Use("copy from an image", image, layout, r->imageExtent.width, r->imageExtent.height);
}
void CmdCopyImage(VkCommandBuffer, VkImage from, VkImageLayout from_layout, VkImage to, VkImageLayout to_layout, uint32_t, const VkImageCopy* r) {
	Use("copy from an image", from, from_layout, r->extent.width, r->extent.height);
	Use("copy to an image", to, to_layout, r->extent.width, r->extent.height);
}
void CmdBlitImage(VkCommandBuffer, VkImage from, VkImageLayout from_layout, VkImage to, VkImageLayout to_layout, uint32_t, const VkImageBlit* r, VkFilter) {
	const auto side = [](int32_t v) { return static_cast<uint32_t>(v); };
	if (g.own_queue) Break("a blit on a compute queue");
	Use("scaling from an image", from, from_layout, side(r->srcOffsets[1].x), side(r->srcOffsets[1].y));
	Use("scaling to an image", to, to_layout, side(r->dstOffsets[1].x), side(r->dstOffsets[1].y));
	const Object* source = Find("Image", from);
	g.scaled.push_back(source != nullptr && source->lent);
}
void CmdClearColorImage(VkCommandBuffer, VkImage image, VkImageLayout layout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*) {
	Use("clearing an image", image, layout, 1, 1);
}
void CmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) {}
void CmdFillBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, uint32_t) {
	g.fills++;
}
void CmdUpdateBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, const void*) {}
void CmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline pipeline) {
	(void)Find("Pipeline", pipeline);
}
void CmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t n, const VkDescriptorSet* sets, uint32_t, const uint32_t*) {
	g.bound.clear();
	for (uint32_t i = 0; i < n; i++) g.bound.push_back(Id(sets[i]));
}
void CmdPushDescriptorSetKHR(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t n, const VkWriteDescriptorSet* writes) {
	g.bound.clear();
	for (uint32_t i = 0; i < n; i++) {
		if (writes[i].pImageInfo == nullptr) continue;
		const Object* view = Find("ImageView", writes[i].pImageInfo->imageView);
		if (view != nullptr) Use("a pushed image", view->seen, writes[i].pImageInfo->imageLayout, 1, 1);
	}
}
void CmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t bytes, const void* data) {
	const auto* p = static_cast<const uint8_t*>(data);
	g.constants.assign(p, p + bytes);
}
void CmdDispatch(VkCommandBuffer, uint32_t x, uint32_t y, uint32_t) {
	Push push {std::exchange(g.constants, {}), x, y};
	for (const uint64_t set: g.bound) { // what the dispatch reads and writes, as it is now
		for (const auto& [at, b]: g.sets[set]) {
			if (b.info.imageView == VK_NULL_HANDLE) { // (FidelityFX fills what a shader leaves unused with nothing, in no layout)
				if (b.info.imageLayout != VK_IMAGE_LAYOUT_UNDEFINED) Break("a binding without its view");
				continue;
			}
			const Object* view  = Find("ImageView", b.info.imageView);
			const Object* image = view != nullptr ? Find("Image", view->seen) : nullptr;
			if (image == nullptr) continue;
			const bool written = b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			// (One to read that nothing was ever written to can be bound: FSR 3's check of the motion has the frame before the first one there, and tells its shader.)
			if (written || image->layout != VK_IMAGE_LAYOUT_UNDEFINED) Use("a bound image", view->seen, b.info.imageLayout, 1, 1);
			const auto needed = written ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
			if ((image->usage & needed) == 0) Break("an image made for 0x%x is bound for 0x%x", image->usage, needed);
			const Object* sampler = b.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? Find("Sampler", b.info.sampler) : nullptr;
			push.images.push_back({image->extent.width, image->extent.height, sampler != nullptr && sampler->linear});
		}
	}
	g.pushes.push_back(std::move(push));
}
void CmdDispatchIndirect(VkCommandBuffer, VkBuffer, VkDeviceSize at) {
	g.pushes.push_back({std::exchange(g.constants, {}), 0, 0, at});
}

// ---- The physical device: the board's two kinds of memory, no extension but the one of HasHalf.
void GetPhysicalDeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures* out) {
	*out = {};
}
void GetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* out) {
	auto* half = static_cast<VkPhysicalDeviceShaderFloat16Int8Features*>(out->pNext);
	if (half != nullptr && half->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES) half->shaderFloat16 = g.half;
}
void GetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* out) {
	*out                                        = {};
	out->limits.minUniformBufferOffsetAlignment = 256;
}
void GetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2* out) {
	auto* ids = static_cast<VkPhysicalDeviceIDProperties*>(out->pNext);
	if (ids != nullptr && ids->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES) FakeVulkan::Uuids(ids->deviceUUID, ids->driverUUID);
}
void GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* out) {
	*out                              = {};
	out->memoryTypeCount              = 2;
	out->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	out->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VkResult EnumerateDeviceExtensionProperties(VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* out) {
	*count = g.half ? 1 : 0;
	if (g.half && out != nullptr) *out = {VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, 1};
	return VK_SUCCESS;
}

#define DEVICE_FUNCTIONS(X)                                                                                                            \
	X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) X(CreateShaderModule) X(DestroyShaderModule)             \
	X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout)                        \
	X(CreateDescriptorPool) X(DestroyDescriptorPool) X(CreateComputePipelines) X(DestroyPipeline) X(CreateImage) X(DestroyImage)       \
	X(CreateBuffer) X(DestroyBuffer) X(GetImageMemoryRequirements) X(GetBufferMemoryRequirements) X(GetMemoryFdPropertiesKHR)          \
	X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(BindImageMemory) X(MapMemory) X(UnmapMemory) X(AllocateDescriptorSets)       \
	X(FreeDescriptorSets) X(UpdateDescriptorSets) X(QueueWaitIdle) X(CmdPipelineBarrier) X(CmdPipelineBarrier2)                        \
	X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdCopyImage) X(CmdBlitImage) X(CmdClearColorImage) X(CmdCopyBuffer)             \
	X(CmdFillBuffer) X(CmdUpdateBuffer) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch) X(CmdDispatchIndirect)             \
	X(CmdPushDescriptorSetKHR) X(GetMemoryFdKHR) X(CreateSemaphore) X(DestroySemaphore) X(GetSemaphoreFdKHR)                           \
	X(GetSemaphoreCounterValue) X(SignalSemaphore) X(WaitSemaphores)
#define PHYSICAL_FUNCTIONS(X)                                                                                                          \
	X(GetPhysicalDeviceFeatures) X(GetPhysicalDeviceFeatures2) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceProperties2)          \
	X(GetPhysicalDeviceMemoryProperties) X(EnumerateDeviceExtensionProperties)

// A stage's thread makes and frees objects while the presenter uses others.
std::mutex g_lock;
template <auto F>
struct Locked;
template <class R, class... A, R (*F)(A...)>
struct Locked<F> {
	static R Call(A... a) {
		std::lock_guard lock(g_lock);
		return F(a...);
	}
};

PFN_vkVoidFunction GetDeviceProcAddr(VkDevice, const char* name) {
#define X(N)                                                                                                                           \
	if (std::strcmp(name, "vk" #N) == 0) return reinterpret_cast<PFN_vkVoidFunction>(Locked<N>::Call);
	DEVICE_FUNCTIONS(X)
#undef X
	return nullptr; // (an extension this device has not)
}

} // namespace

void Restart(long fail_at) {
	g         = {};
	g.fail_at = fail_at;
	NewTimeline();
	g_timeline.looked_at                  = false;
}
void FailAt(long call) {
	g.fail_at = g.calls + call;
}
long Calls() {
	return g.calls;
}
void AtCall(long call, std::function<void()> then) {
	g.then_at = call;
	g.then    = std::move(then);
}
long LastImage() {
	return g.last_image;
}
uint64_t Bytes() {
	uint64_t bytes = 0;
	for (const auto& [id, o]: g.objects) bytes += o.lent ? 0 : o.bytes;
	return bytes;
}
int Living(const char* kind) {
	return static_cast<int>(std::count_if(g.objects.begin(), g.objects.end(), [&](const auto& entry) {
		return !entry.second.lent && (kind == nullptr || std::strcmp(entry.second.kind, kind) == 0);
	}));
}
std::string Inventory() {
	std::map<std::string, int> kinds;
	for (const auto& [id, o]: g.objects) {
		if (!o.lent) kinds[o.kind]++;
	}
	std::string text = std::to_string(Bytes()) + " bytes";
	for (const auto& [kind, n]: kinds) text += ", " + std::to_string(n) + " " + kind;
	return text;
}
const std::vector<std::string>& Broken() {
	return g.broken;
}

vk::Image PresenterImage(vk::Extent2D extent, vk::Format /*format*/, vk::ImageLayout layout) {
	std::lock_guard lock(g_lock);
	g.next += 0x10;
	Object o;
	o.kind   = "Image";
	o.lent   = true;
	o.extent = {extent.width, extent.height, 1};
	o.layout = static_cast<VkImageLayout>(layout);
	g.objects.emplace(g.next, std::move(o));
	return reinterpret_cast<VkImage>(g.next);
}
vk::ImageView PresenterView(vk::Image image) {
	std::lock_guard lock(g_lock);
	g.next += 0x10;
	Object o;
	o.kind = "ImageView";
	o.lent = true;
	o.seen = image;
	g.objects.emplace(g.next, std::move(o));
	return reinterpret_cast<VkImageView>(g.next);
}
void MoveTo(vk::Image image, vk::ImageLayout layout) {
	if (Object* o = Find("Image", static_cast<VkImage>(image)); o != nullptr) o->layout = static_cast<VkImageLayout>(layout);
}

std::vector<Push> TakePushes() {
	return std::exchange(g.pushes, {});
}
std::vector<bool> TakeScaled() {
	return std::exchange(g.scaled, {});
}
void HasHalf(Libs::Graphics::GraphicContext& graphics) {
	g.half                          = true;
	graphics.shader_float16_enabled = true;
}
int HalfShaders() {
	return g.half_shaders;
}
int Fills() {
	return g.fills;
}

void Signal(uint64_t value) {
	std::lock_guard lock(g_timeline.mutex);
	Reach(value);
	if (!AllSignalled()) return;
	for (const uint64_t next: std::exchange(g_timeline.behind, {})) Reach(next);
}
void SignalInOrder(uint64_t value) {
	std::lock_guard lock(g_timeline.mutex);
	if (AllSignalled()) return Reach(value);
	g_timeline.behind.push_back(value);
}
void Await(uint64_t value) {
	g_timeline.awaited = value;
}
bool AllSignalled() {
	return g_timeline.value >= g_timeline.awaited;
}
bool TimelineLeft() {
	return g_timeline.looked_at;
}
void Uuids(uint8_t (&device)[VK_UUID_SIZE], uint8_t (&driver)[VK_UUID_SIZE]) {
	std::fill(std::begin(device), std::end(device), 0x1b);
	std::fill(std::begin(driver), std::end(driver), 0x2c);
}

void HasOwnQueue(Libs::Graphics::GraphicContext& graphics) {
	g.own_queue                   = true;
	graphics.present_queue        = kOwnQueue;
	graphics.present_queue_family = 1;
	graphics.both_queue_families  = {0, 1};
}
void FailUsageView(int which) {
	g.usage_view_to_fail = which;
}
int OwnQueueWaits() {
	return g.own_queue_waits;
}
void Prepare(Libs::Graphics::GraphicContext& graphics) {
	auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;
#define X(N) d.vk##N = Locked<N>::Call;
	DEVICE_FUNCTIONS(X)
	PHYSICAL_FUNCTIONS(X)
#undef X
	d.vkGetDeviceProcAddr           = GetDeviceProcAddr;
	graphics.device                 = reinterpret_cast<VkDevice>(0x11);
	graphics.physical_device        = reinterpret_cast<VkPhysicalDevice>(0x12);
	graphics.queue                  = reinterpret_cast<VkQueue>(0x13);
	graphics.dma_buf_import_enabled        = true;
	graphics.external_semaphore_fd_enabled = true;
	VkPhysicalDeviceMemoryProperties memory;
	GetPhysicalDeviceMemoryProperties(VK_NULL_HANDLE, &memory);
	graphics.physical_device_memory_properties = memory;
}

} // namespace FakeVulkan

// The emulator's allocator, as far as the generators use it: an image or a buffer together with its memory.
namespace Libs::Graphics {
bool GraphicContext::CreateImage(const vk::ImageCreateInfo& info, VulkanImage& out) {
	const auto&        i = static_cast<const VkImageCreateInfo&>(info);
	FakeVulkan::Object o = FakeVulkan::Describe(i);
	o.bytes              = FakeVulkan::ImageBytes(i);
	VkImage         image = VK_NULL_HANDLE;
	std::lock_guard lock(FakeVulkan::g_lock);
	FakeVulkan::OfBothQueues("an image", i.sharingMode);
	if (FakeVulkan::Make("Image", &image, std::move(o)) != VK_SUCCESS) return false;
	out.image  = image;
	out.format = info.format;
	out.usage  = info.usage;
	return true;
}
void GraphicContext::DeleteImage(VulkanImage& image) {
	std::lock_guard lock(FakeVulkan::g_lock);
	FakeVulkan::Destroy("Image", static_cast<VkImage>(image.image));
	image.image = nullptr;
}
} // namespace Libs::Graphics

extern "C" {
VkResult vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo* info, const VmaAllocationCreateInfo* how, VkBuffer* out, VmaAllocation* allocation,
                         VmaAllocationInfo* made) {
	FakeVulkan::OfBothQueues("a buffer", info->sharingMode);
	FakeVulkan::Object o;
	o.bytes = info->size;
	*made   = {};
	if ((how->flags & VMA_ALLOCATION_CREATE_MAPPED_BIT) != 0) {
		o.mapped          = std::make_unique<std::vector<char>>(info->size);
		made->pMappedData = o.mapped->data();
	}
	*allocation = nullptr;
	std::lock_guard lock(FakeVulkan::g_lock);
	return FakeVulkan::Make("Buffer", out, std::move(o));
}
void vmaDestroyBuffer(VmaAllocator, VkBuffer buffer, VmaAllocation) {
	std::lock_guard lock(FakeVulkan::g_lock);
	FakeVulkan::Destroy("Buffer", buffer);
}
VkResult vmaFlushAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize) {
	return VK_SUCCESS;
}
VkResult vmaInvalidateAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize) {
	return VK_SUCCESS;
}
}
