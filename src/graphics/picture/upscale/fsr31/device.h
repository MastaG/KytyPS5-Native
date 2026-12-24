// The server's own Vulkan device with one queue. Not the presenter's: nothing is shared with its submissions or its lifetime.
#pragma once
#include <cstdint>
#include <vector>

#include "graphics/picture/upscale/fsr31/deviceFunctions.h"
#include "graphics/picture/upscale/fsr31/shortage.h"

namespace Picture::Upscale::Fsr31 {

class Device {
public:
	explicit Device(Shortage& shortage): shortage_(shortage) {}
	~Device();
	Device(const Device&)            = delete;
	Device& operator=(const Device&) = delete;

	// False: there is none, and the log says why. The presenter must have opened Vulkan before.
	bool Make(bool graphics_queue);

	[[nodiscard]] VkDevice               Get() const { return device_; }
	[[nodiscard]] const DeviceFunctions& Vk() const { return vk_; }
	[[nodiscard]] VkPhysicalDevice       Physical() const { return physical_; }
	[[nodiscard]] VkQueue                Queue() const { return queue_; }
	[[nodiscard]] uint32_t               Family() const { return family_; } // the queue's
	[[nodiscard]] bool                   Timestamps() const { return timestamps_; }
	[[nodiscard]] double                 TickNs() const { return properties_.limits.timestampPeriod; }
	// For FidelityFX, which asks for its functions itself.
	[[nodiscard]] PFN_vkGetDeviceProcAddr Loader() const { return instance_vk_.vkGetDeviceProcAddr; }
	// The first memory type of the GPU's own among `allowed`, a bit each; UINT32_MAX: none.
	[[nodiscard]] uint32_t LocalMemoryType(uint32_t allowed) const;
	// The server's, for all that works on this device.
	[[nodiscard]] Shortage& Short() const { return shortage_; }

private:
	bool MakeInstance();
	bool FindGpu();
	bool FindQueue(bool graphics_queue);
	bool FindExtensions(std::vector<const char*>* names) const;
	bool MakeDevice(const std::vector<const char*>& extensions);

	Shortage&                        shortage_;
	InstanceFunctions                instance_vk_;
	DeviceFunctions                  vk_;
	VkInstance                       instance_ = VK_NULL_HANDLE;
	VkPhysicalDevice                 physical_ = VK_NULL_HANDLE;
	VkPhysicalDeviceProperties       properties_ {};
	VkPhysicalDeviceMemoryProperties memory_ {};
	VkDevice                         device_       = VK_NULL_HANDLE;
	VkQueue                          queue_        = VK_NULL_HANDLE;
	uint32_t                         family_       = 0;
	bool                             compute_only_ = false, timestamps_ = false;
};

} // namespace Picture::Upscale::Fsr31
