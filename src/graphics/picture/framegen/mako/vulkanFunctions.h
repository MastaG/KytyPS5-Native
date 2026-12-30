// The Vulkan functions used with MAKO FG's program, asked of the device by name: the export of memory and semaphores is an extension the
// device has only when MAKO FG was chosen at the start, and one that is missing must be said, not called.
#pragma once
#include "graphics/host_gpu/vulkanCommon.h"

#include <string_view>

namespace Picture::FrameGen::Mako {

#define KYTY_MAKO_VK_FUNCS(X)                                                                                                            \
	X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory)          \
	X(vkGetMemoryFdKHR) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkGetSemaphoreFdKHR)     \
	X(vkSignalSemaphore) X(vkGetSemaphoreCounterValue) X(vkWaitSemaphores) X(vkCreateSampler) X(vkDestroySampler)                        \
	X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)                      \
	X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCmdPipelineBarrier)        \
	X(vkCmdBindPipeline) X(vkCmdPushDescriptorSetKHR) X(vkCmdPushConstants) X(vkCmdDispatch)

struct VulkanFunctions {
#define KYTY_MAKO_VK_MEMBER(n) PFN_##n n = nullptr;
	KYTY_MAKO_VK_FUNCS(KYTY_MAKO_VK_MEMBER)
#undef KYTY_MAKO_VK_MEMBER

	// Null: all are there; else the name of the first that is missing. `semaphores`: shared ones too, for which the device needs an extension.
	const char* Load(VkDevice device, bool semaphores = true) {
		const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
		if (get == nullptr) return "vkGetDeviceProcAddr";
#define KYTY_MAKO_VK_LOAD(n)                                                                                                             \
	n = reinterpret_cast<PFN_##n>(get(device, #n));                                                                                      \
	if (n == nullptr && (semaphores || std::string_view(#n) != "vkGetSemaphoreFdKHR")) return #n;
		KYTY_MAKO_VK_FUNCS(KYTY_MAKO_VK_LOAD)
#undef KYTY_MAKO_VK_LOAD
		return nullptr;
	}
};
#undef KYTY_MAKO_VK_FUNCS

} // namespace Picture::FrameGen::Mako
