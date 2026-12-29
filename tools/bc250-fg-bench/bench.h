// What the benches of this folder share: a device as the emulator makes it, timestamps around every dispatch of the FidelityFX backend, images.
#pragma once
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_interface.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#define CHECK(x)                                                                    \
	do {                                                                            \
		if (const auto r_ = (x); r_ != 0) {                                         \
			std::fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, (int)r_); \
			std::exit(1);                                                           \
		}                                                                           \
	} while (0)

extern "C" { // (what ffxVulkanCalls.cpp is to the emulator)
void kyty_ffx_vkGetPhysicalDeviceFeatures(VkPhysicalDevice d, VkPhysicalDeviceFeatures* f) { vkGetPhysicalDeviceFeatures(d, f); }
void kyty_ffx_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* f) { vkGetPhysicalDeviceFeatures2(d, f); }
void kyty_ffx_vkGetPhysicalDeviceProperties(VkPhysicalDevice d, VkPhysicalDeviceProperties* p) { vkGetPhysicalDeviceProperties(d, p); }
void kyty_ffx_vkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2* p) { vkGetPhysicalDeviceProperties2(d, p); }
void kyty_ffx_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties* p) {
	vkGetPhysicalDeviceMemoryProperties(d, p);
	// (The backend wants device memory the host cannot see. A software device has one type for all: it is shown twice, the second time as such;
	// Requirements and Allocate below know.)
	if (p->memoryTypeCount == 1) {
		p->memoryTypes[1] = p->memoryTypes[0];
		p->memoryTypes[1].propertyFlags &= ~VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		p->memoryTypeCount = 2;
	}
}
VkResult kyty_ffx_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice d, const char* l, uint32_t* n, VkExtensionProperties* p) {
	return vkEnumerateDeviceExtensionProperties(d, l, n, p);
}
PFN_vkVoidFunction kyty_ffx_vkGetDeviceProcAddr(VkDevice d, const char* n) { return vkGetDeviceProcAddr(d, n); }
}

namespace {

VkInstance       instance;
VkDevice         dev;
VkPhysicalDevice phys;
VkQueue          queue;
VkQueryPool      queries;
float            tick_ns;

// ---- Timestamps around every dispatch of the backend, by the name of its pipeline.
constexpr uint32_t                kQueries = 256;
bool                              isolate  = false; // a full barrier after each dispatch, so that a pass is timed alone
uint32_t                          used     = 0;
std::vector<std::string>          names; // of the dispatches of this command buffer
std::map<VkPipeline, std::string> pipelines;
std::string                       bound;
FfxCreatePipelineFunc             real_create_pipeline;
FfxGetDeviceCapabilitiesFunc      real_capabilities;
bool                              half_now = false; // for the contexts being made

void FullBarrier(VkCommandBuffer c) {
	VkMemoryBarrier b {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
	                   VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
	vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
void VKAPI_CALL BindPipeline(VkCommandBuffer c, VkPipelineBindPoint p, VkPipeline pipe) {
	bound = pipelines[pipe];
	vkCmdBindPipeline(c, p, pipe);
}
void VKAPI_CALL Dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) {
	if (!isolate) return vkCmdDispatch(c, x, y, z);
	FullBarrier(c);
	vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, used++);
	vkCmdDispatch(c, x, y, z);
	FullBarrier(c);
	vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, used++);
	names.push_back(bound);
}
bool OneMemoryType() {
	VkPhysicalDeviceMemoryProperties p;
	vkGetPhysicalDeviceMemoryProperties(phys, &p);
	return p.memoryTypeCount == 1;
}
void VKAPI_CALL ImageRequirements(VkDevice d, VkImage i, VkMemoryRequirements* r) {
	vkGetImageMemoryRequirements(d, i, r);
	r->memoryTypeBits = 3;
}
void VKAPI_CALL BufferRequirements(VkDevice d, VkBuffer i, VkMemoryRequirements* r) {
	vkGetBufferMemoryRequirements(d, i, r);
	r->memoryTypeBits = 3;
}
VkResult VKAPI_CALL Allocate(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* c, VkDeviceMemory* m) {
	auto info            = *i;
	info.memoryTypeIndex = 0;
	return vkAllocateMemory(d, &info, c, m);
}
extern bool stats; // (below)
VkResult VKAPI_CALL CreatePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*);
PFN_vkVoidFunction VKAPI_CALL ProcAddr(VkDevice d, const char* name) {
	if (static const bool one = OneMemoryType(); one) {
		if (!std::strcmp(name, "vkGetImageMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(&ImageRequirements);
		if (!std::strcmp(name, "vkGetBufferMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(&BufferRequirements);
		if (!std::strcmp(name, "vkAllocateMemory")) return reinterpret_cast<PFN_vkVoidFunction>(&Allocate);
	}
	if (stats && !std::strcmp(name, "vkCreateComputePipelines")) return reinterpret_cast<PFN_vkVoidFunction>(&CreatePipelines);
	if (!std::strcmp(name, "vkCmdDispatch")) return reinterpret_cast<PFN_vkVoidFunction>(&Dispatch);
	if (!std::strcmp(name, "vkCmdBindPipeline")) return reinterpret_cast<PFN_vkVoidFunction>(&BindPipeline);
	return vkGetDeviceProcAddr(d, name);
}
// --stats: what the compiler made of each pass (ACO's own numbers), and its code into a folder; needs no GPU.
bool        stats = false;
std::string code_dir;
VkResult VKAPI_CALL CreatePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* p) {
	auto info = *i;
	info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
	return vkCreateComputePipelines(d, c, n, &info, a, p);
}
std::map<std::string, std::map<std::string, uint64_t>> Stats(const char* side) {
	const auto get_stats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR"));
	const auto get_code =
	    reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableInternalRepresentationsKHR"));
	std::map<std::string, std::map<std::string, uint64_t>> all;
	for (const auto& [pipe, name]: pipelines) {
		VkPipelineExecutableInfoKHR               e {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, pipe, 0};
		uint32_t                                  n = 64;
		std::vector<VkPipelineExecutableStatisticKHR> v(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
		get_stats(dev, &e, &n, v.data());
		for (uint32_t k = 0; k < n; k++) all[name][v[k].name] = v[k].value.u64;
		if (code_dir.empty()) continue;
		n = 0;
		get_code(dev, &e, &n, nullptr);
		std::vector<VkPipelineExecutableInternalRepresentationKHR> r(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
		get_code(dev, &e, &n, r.data());
		std::vector<std::string> text(n);
		for (uint32_t k = 0; k < n; k++) text[k].resize(r[k].dataSize), r[k].pData = text[k].data();
		get_code(dev, &e, &n, r.data());
		for (uint32_t k = 0; k < n; k++) {
			std::string kind = r[k].name;
			for (char& ch: kind)
				if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
			std::ofstream(code_dir + "/" + side + "-" + name + "-" + kind + ".txt") << text[k].c_str();
		}
	}
	return all;
}
FfxErrorCode CreatePipeline(FfxInterface* i, FfxEffect e, FfxPass p, uint32_t o, const FfxPipelineDescription* d, FfxUInt32 id, FfxPipelineState* out) {
	const auto r = real_create_pipeline(i, e, p, o, d, id, out);
	std::string s;
	for (const wchar_t* w = d->name; *w; w++) s += static_cast<char>(*w);
	pipelines[reinterpret_cast<VkPipeline>(out->pipeline)] = s;
	return r;
}
FfxErrorCode Capabilities(FfxInterface* i, FfxDeviceCapabilities* c) {
	const auto r     = real_capabilities(i, c);
	c->fp16Supported = half_now;
	return r;
}

// ---- Images and buffers
uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
	VkPhysicalDeviceMemoryProperties p;
	vkGetPhysicalDeviceMemoryProperties(phys, &p);
	for (uint32_t i = 0; i < p.memoryTypeCount; i++)
		if ((bits >> i & 1u) && (p.memoryTypes[i].propertyFlags & want) == want) return i;
	std::fprintf(stderr, "no memory type\n");
	std::exit(1);
}
struct Image {
	VkImage           image = VK_NULL_HANDLE;
	VkImageCreateInfo info {};
};
Image MakeImage(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
	Image i;
	i.info               = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	i.info.imageType     = VK_IMAGE_TYPE_2D;
	i.info.format        = f;
	i.info.extent        = {w, h, 1};
	i.info.mipLevels     = 1;
	i.info.arrayLayers   = 1;
	i.info.samples       = VK_SAMPLE_COUNT_1_BIT;
	i.info.tiling        = VK_IMAGE_TILING_OPTIMAL;
	i.info.usage         = usage;
	CHECK(vkCreateImage(dev, &i.info, nullptr, &i.image));
	VkMemoryRequirements m;
	vkGetImageMemoryRequirements(dev, i.image, &m);
	VkMemoryAllocateInfo a {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, m.size, MemoryType(m.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
	VkDeviceMemory       mem;
	CHECK(vkAllocateMemory(dev, &a, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, i.image, mem, 0));
	return i;
}
struct Buffer {
	VkBuffer buffer;
	uint8_t* data;
};
Buffer MakeBuffer(VkDeviceSize size) {
	Buffer             b;
	VkBufferCreateInfo i {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	i.size  = size;
	i.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	CHECK(vkCreateBuffer(dev, &i, nullptr, &b.buffer));
	VkMemoryRequirements m;
	vkGetBufferMemoryRequirements(dev, b.buffer, &m);
	VkMemoryAllocateInfo a {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, m.size,
	                        MemoryType(m.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)};
	VkDeviceMemory       mem;
	CHECK(vkAllocateMemory(dev, &a, nullptr, &mem));
	CHECK(vkBindBufferMemory(dev, b.buffer, mem, 0));
	CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b.data)));
	return b;
}
void Move(VkCommandBuffer c, const Image& i, VkImageLayout from, VkImageLayout to) {
	VkImageMemoryBarrier b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	b.oldLayout = from, b.newLayout = to;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image            = i.image;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}
VkBufferImageCopy Whole(const Image& i, VkDeviceSize offset) {
	VkBufferImageCopy r {};
	r.bufferOffset     = offset;
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent      = i.info.extent;
	return r;
}
VkCommandBuffer command;
VkFence         fence;
void            Start() {
    VkCommandBufferBeginInfo b {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(command, &b));
}
void Finish() {
	CHECK(vkEndCommandBuffer(command));
	VkSubmitInfo s {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	s.commandBufferCount = 1;
	s.pCommandBuffers    = &command;
	CHECK(vkQueueSubmit(queue, 1, &s, fence));
	CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, ~0ull));
	CHECK(vkResetFences(dev, 1, &fence));
}

double Quantile(std::vector<double> v, double q) {
	std::sort(v.begin(), v.end());
	return v.empty() ? 0 : v[static_cast<size_t>(q * (v.size() - 1) + 0.5)];
}
std::string Clock() {
	std::string best;
	for (int h = 0; h < 12; h++) {
		std::ifstream f("/sys/class/drm/card" + std::to_string(h / 6) + "/device/hwmon/hwmon" + std::to_string(h % 6) + "/freq1_input");
		if (std::string s; f >> s) best = s;
	}
	return best;
}

// The device, queue, query pool, command buffer and fence above.
void MakeDevice() {
	// The device as vulkanWindow.cpp makes it, as far as shaders notice, with 16-bit floats.
	VkApplicationInfo    app {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "fg_bench", 1, nullptr, 0, VK_API_VERSION_1_3};
	VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ici.pApplicationInfo = &app;
	CHECK(vkCreateInstance(&ici, nullptr, &instance));
	uint32_t n = 1;
	vkEnumeratePhysicalDevices(instance, &n, &phys);
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(phys, &props);
	tick_ns = props.limits.timestampPeriod;
	std::printf("device %s\n", props.deviceName);
	VkPhysicalDeviceRobustness2FeaturesEXT rob {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
	VkPhysicalDeviceVulkan13Features       f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &rob};
	VkPhysicalDeviceVulkan12Features       f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
	VkPhysicalDeviceVulkan11Features       f11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
	VkPhysicalDeviceFeatures2              f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
	vkGetPhysicalDeviceFeatures2(phys, &f2);
	const auto rob_has = rob;
	f2.features        = {};
	f2.features.fragmentStoresAndAtomics = f2.features.samplerAnisotropy = f2.features.robustBufferAccess = f2.features.shaderInt64 = VK_TRUE;
	f2.features.shaderStorageImageWriteWithoutFormat = f2.features.shaderImageGatherExtended = f2.features.shaderInt16 = VK_TRUE;
	f11       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
	f12       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
	f13       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &rob};
	rob       = rob_has;
	rob.pNext = nullptr;
	f11.storageBuffer16BitAccess = f12.shaderFloat16 = f12.timelineSemaphore = f12.bufferDeviceAddress = VK_TRUE;
	f12.shaderSampledImageArrayNonUniformIndexing = f12.shaderStorageBufferArrayNonUniformIndexing = f12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
	f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingUpdateUnusedWhilePending = f12.descriptorBindingPartiallyBound = VK_TRUE;
	f13.synchronization2 = f13.dynamicRendering = f13.robustImageAccess = f13.subgroupSizeControl = VK_TRUE;
	const float             prio = 1.0f;
	VkDeviceQueueCreateInfo q {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &prio};
	const char*             ext[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, &f2,
	                                                                     VK_TRUE};
	const char*        ext_stats[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
	VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, stats ? static_cast<void*>(&executables) : &f2, 0, 1, &q, 0, nullptr, 2u,
	                        stats ? ext_stats : ext};
	CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
	vkGetDeviceQueue(dev, 0, 0, &queue);
	VkQueryPoolCreateInfo qp {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, kQueries};
	CHECK(vkCreateQueryPool(dev, &qp, nullptr, &queries));
	VkCommandPoolCreateInfo cp {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
	VkCommandPool           pool;
	CHECK(vkCreateCommandPool(dev, &cp, nullptr, &pool));
	VkCommandBufferAllocateInfo ca {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
	CHECK(vkAllocateCommandBuffers(dev, &ca, &command));
	VkFenceCreateInfo fc {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	CHECK(vkCreateFence(dev, &fc, nullptr, &fence));
}

} // namespace
