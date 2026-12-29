// SPDX-License-Identifier: GPL-3.0-or-later
#include "shared_device.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <dlfcn.h>

namespace {

KLsfgHost           g_host {};
PFN_vkGetDeviceProcAddr g_device_proc = nullptr;
VkCommandPool       g_pool    = VK_NULL_HANDLE;
VkCommandBuffer     g_barrier = VK_NULL_HANDLE; // all that was submitted before, before all that comes

template <class T>
T InstanceFunction(const char* name) {
	return reinterpret_cast<T>(g_host.get_instance_proc_addr(g_host.instance, name));
}
template <class T>
T DeviceFunction(const char* name) {
	return reinterpret_cast<T>(g_device_proc(g_host.device, name));
}

class QueueLock {
public:
	QueueLock() { g_host.lock(g_host.user); }
	~QueueLock() { g_host.unlock(g_host.user); }
	QueueLock(const QueueLock&)            = delete;
	QueueLock& operator=(const QueueLock&) = delete;
};

// ---- What MAKO makes for itself

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* out) {
	*out = g_host.instance;
	return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance, uint32_t* count, VkPhysicalDevice* out) {
	if (out != nullptr && *count >= 1) *out = g_host.physical_device;
	*count = 1;
	return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice* out) {
	*out = g_host.device;
	return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice, const VkAllocationCallbacks*) {}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* out) {
	*out = g_host.queue;
}

// ---- What it asks of the GPU: what this device was made with, not what it could have been

VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFeatures2(VkPhysicalDevice physical, VkPhysicalDeviceFeatures2* out) {
	InstanceFunction<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2")(physical, out);
	if (g_host.storage_image_extended_formats == 0) out->features.shaderStorageImageExtendedFormats = VK_FALSE;
	for (auto* s = static_cast<VkBaseOutStructure*>(out->pNext); s != nullptr; s = s->pNext) {
		if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES && g_host.shader_float16 == 0) {
			reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(s)->shaderFloat16 = VK_FALSE;
		}
		if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT && g_host.robust_image_access2 == 0) {
			reinterpret_cast<VkPhysicalDeviceRobustness2FeaturesEXT*>(s)->robustImageAccess2 = VK_FALSE;
		}
	}
}

// (MAKO takes the first family that computes: Kyty's is the only one that does.)
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physical, uint32_t* count, VkQueueFamilyProperties* out) {
	InstanceFunction<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties")(physical, count, out);
	for (uint32_t i = 0; out != nullptr && i < *count; i++) {
		if (i != g_host.queue_family) out[i].queueFlags = 0;
	}
}

// ---- The queue

// What MAKO waits for was submitted to this queue before, by Kyty or by itself: a barrier does, and the kernel sees nothing to wait for.
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
	const auto                                 submit = DeviceFunction<PFN_vkQueueSubmit>("vkQueueSubmit");
	std::vector<VkSubmitInfo>                  all(submits, submits + count);
	std::vector<VkTimelineSemaphoreSubmitInfo> values(count);
	std::vector<std::vector<VkCommandBuffer>>  commands(count);
	for (uint32_t i = 0; i < count; i++) {
		auto& s = all[i];
		if (s.waitSemaphoreCount == 0) continue;
		commands[i].push_back(g_barrier);
		commands[i].insert(commands[i].end(), s.pCommandBuffers, s.pCommandBuffers + s.commandBufferCount);
		s.waitSemaphoreCount = 0;
		s.commandBufferCount = static_cast<uint32_t>(commands[i].size());
		s.pCommandBuffers    = commands[i].data();
		if (const auto* next = static_cast<const VkTimelineSemaphoreSubmitInfo*>(s.pNext);
		    next != nullptr && next->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
			values[i]                         = *next;
			values[i].waitSemaphoreValueCount = 0;
			s.pNext                           = &values[i];
		}
	}
	const QueueLock lock;
	return submit(queue, count, all.data(), fence);
}

// Kyty's other work goes on: only what was submitted until now is waited for, and the queue is free meanwhile.
VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device) {
	VkFenceCreateInfo info {};
	info.sType     = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	VkFence  fence = VK_NULL_HANDLE;
	VkResult r     = DeviceFunction<PFN_vkCreateFence>("vkCreateFence")(device, &info, nullptr, &fence);
	if (r != VK_SUCCESS) return r;
	{
		const QueueLock lock;
		r = DeviceFunction<PFN_vkQueueSubmit>("vkQueueSubmit")(g_host.queue, 0, nullptr, fence);
	}
	if (r == VK_SUCCESS) r = DeviceFunction<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &fence, VK_TRUE, UINT64_MAX);
	DeviceFunction<PFN_vkDestroyFence>("vkDestroyFence")(device, fence, nullptr);
	return r;
}

template <class T>
PFN_vkVoidFunction Own(T function) {
	return reinterpret_cast<PFN_vkVoidFunction>(function);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceProc(VkDevice device, const char* name) {
	const std::string_view n = name;
	if (n == "vkDestroyDevice") return Own(DestroyDevice);
	if (n == "vkGetDeviceQueue") return Own(GetDeviceQueue);
	if (n == "vkQueueSubmit") return Own(QueueSubmit);
	if (n == "vkDeviceWaitIdle") return Own(DeviceWaitIdle);
	const auto function = g_device_proc(device, name);
	if (function != nullptr || !n.ends_with("KHR")) return function;
	return g_device_proc(device, std::string(n.substr(0, n.size() - 3)).c_str()); // (of the core by now, and not asked for as an extension)
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL InstanceProc(VkInstance, const char* name) {
	const std::string_view n = name;
	if (n == "vkCreateInstance") return Own(CreateInstance);
	if (n == "vkDestroyInstance") return Own(DestroyInstance);
	if (n == "vkEnumeratePhysicalDevices") return Own(EnumeratePhysicalDevices);
	if (n == "vkCreateDevice") return Own(CreateDevice);
	if (n == "vkGetPhysicalDeviceFeatures2") return Own(GetPhysicalDeviceFeatures2);
	if (n == "vkGetPhysicalDeviceQueueFamilyProperties") return Own(GetPhysicalDeviceQueueFamilyProperties);
	if (n == "vkGetDeviceProcAddr") return Own(DeviceProc);
	return g_host.get_instance_proc_addr(g_host.instance, name);
}

} // namespace

// MAKO takes Vulkan's first function from the loader with dlsym (CMakeLists.txt: --wrap=dlsym, for this library alone).
extern "C" void* __real_dlsym(void* library, const char* name);
extern "C" void* __wrap_dlsym(void* library, const char* name) {
	if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<void*>(InstanceProc);
	return __real_dlsym(library, name);
}

bool SharedDevice::Begin(const KLsfgHost& host) {
	g_host        = host;
	g_device_proc = InstanceFunction<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
	if (g_device_proc == nullptr) return false;
	VkCommandPoolCreateInfo pool {};
	pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.queueFamilyIndex = host.queue_family;
	if (DeviceFunction<PFN_vkCreateCommandPool>("vkCreateCommandPool")(host.device, &pool, nullptr, &g_pool) != VK_SUCCESS) return false;
	VkCommandBufferAllocateInfo buffer {};
	buffer.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	buffer.commandPool        = g_pool;
	buffer.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	buffer.commandBufferCount = 1;
	VkCommandBufferBeginInfo begin {};
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
	if (DeviceFunction<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(host.device, &buffer, &g_barrier) != VK_SUCCESS ||
	    DeviceFunction<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(g_barrier, &begin) != VK_SUCCESS) {
		End();
		return false;
	}
	VkMemoryBarrier all {};
	all.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	all.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	all.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DeviceFunction<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(g_barrier, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0,
	                                                                 nullptr, 0, nullptr);
	if (DeviceFunction<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(g_barrier) != VK_SUCCESS) {
		End();
		return false;
	}
	return true;
}

void SharedDevice::End() {
	if (g_pool != VK_NULL_HANDLE) DeviceFunction<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(g_host.device, g_pool, nullptr);
	g_pool    = VK_NULL_HANDLE;
	g_barrier = VK_NULL_HANDLE;
}
