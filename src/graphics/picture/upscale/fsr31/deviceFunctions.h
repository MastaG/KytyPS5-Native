// The Vulkan functions the server uses, asked of its own instance and device.
#pragma once
#include "graphics/host_gpu/vulkanCommon.h"

namespace Picture::Upscale::Fsr31 {

#define KYTY_FSR31_INSTANCE(X)                                                                                                         \
	X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)    \
	X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFeatures2) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice)   \
	X(vkGetDeviceProcAddr)
#define KYTY_FSR31_DEVICE(X)                                                                                                           \
	X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements)                          \
	X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkGetMemoryFdKHR) X(vkCreateCommandPool) X(vkDestroyCommandPool)        \
	X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier)            \
	X(vkCmdWriteTimestamp) X(vkCmdResetQueryPool) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkQueueSubmit) \
	X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences)
#define KYTY_FSR31_MEMBER(n) PFN_##n n = nullptr;
#define KYTY_FSR31_LOAD(n)                                                                                                             \
	n = reinterpret_cast<PFN_##n>(get(from, #n));                                                                                      \
	if (n == nullptr) missing = #n;

// Load answers the name of one that is not there; null: all are.
struct InstanceFunctions {
	KYTY_FSR31_INSTANCE(KYTY_FSR31_MEMBER)
	const char* Load(PFN_vkGetInstanceProcAddr get, VkInstance from) {
		const char* missing = nullptr;
		KYTY_FSR31_INSTANCE(KYTY_FSR31_LOAD)
		return missing;
	}
};
struct DeviceFunctions {
	KYTY_FSR31_DEVICE(KYTY_FSR31_MEMBER)
	const char* Load(PFN_vkGetDeviceProcAddr get, VkDevice from) {
		const char* missing = nullptr;
		KYTY_FSR31_DEVICE(KYTY_FSR31_LOAD)
		return missing;
	}
};

#undef KYTY_FSR31_LOAD
#undef KYTY_FSR31_MEMBER
#undef KYTY_FSR31_DEVICE
#undef KYTY_FSR31_INSTANCE

} // namespace Picture::Upscale::Fsr31
