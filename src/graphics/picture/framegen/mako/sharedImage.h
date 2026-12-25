// An image Kyty makes and mako-fg-host imports. The program's rule for it: exactly STORAGE | SAMPLED, optimal, exclusive, memory of its
// own, shared as an opaque fd; it stays in GENERAL layout, into which the program's context brings all of them when it is opened (its guide,
// engine/docs/mako-fg/LINUX.md, "Submit frames"), so Kyty takes over even the first time from GENERAL.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/vulkanFunctions.h"

namespace Picture::FrameGen::Mako {

struct SharedImage {
	VkImage        image  = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkImageView    view   = VK_NULL_HANDLE;

	// *fd: for the program, the caller closes it. False: what was made so far is freed by Destroy.
	bool Create(const VulkanFunctions& vk, const Libs::Graphics::GraphicContext& graphics, vk::Extent2D extent, VkFormat format, int* fd);
	void Destroy(const VulkanFunctions& vk, VkDevice device); // the GPU is done with it
};

} // namespace Picture::FrameGen::Mako
