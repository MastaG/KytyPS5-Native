// SPDX-License-Identifier: GPL-3.0-or-later
// Kyty's Vulkan device in place of one of MAKO's own. MAKO's backend makes an instance and a device for itself; here those calls are answered with what
// Kyty has, so that the model's work goes into Kyty's own queue.
//
// Why: on a device of its own the model waits on the GPU for Kyty's copy, and Kyty's next copy for the model. Whatever waits is not ready yet, and a game's
// frame can go first at each of the two places. In PPSA38500 that is one job of 20 ms: a frame that takes the model 2 ms was done after 28 ms (2026-12-29).
// In one queue all three go one behind the other.
#pragma once
#include <vulkan/vulkan_core.h>

#include <cstdint>

// As in Kyty's src/graphics/picture/framegen/lsfg/backend.h.
struct KLsfgHost {
	VkInstance                instance;
	VkPhysicalDevice          physical_device;
	VkDevice                  device;
	VkQueue                   queue;
	uint32_t                  queue_family;
	PFN_vkGetInstanceProcAddr get_instance_proc_addr;
	// The queue is shared with other threads: every use of it is between these two.
	void (*lock)(void* user);
	void (*unlock)(void* user);
	void* user;
	// What the device was made with: 1 or 0 each. (Writes to storage images without a format always are.)
	int shader_float16, robust_image_access2, storage_image_extended_formats;
};

namespace SharedDevice {

// Before MAKO's instance is made, and after it is gone. One at a time. False: a function of Vulkan is missing.
bool Begin(const KLsfgHost& host);
void End();

} // namespace SharedDevice
