#include "graphics/picture/upscale/fsr31/device.h"

#include <algorithm>
#include <cstring>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/fsr31/deviceRules.h"

namespace Picture::Upscale::Fsr31 {
namespace {
bool AllThere(const char* missing) { // of the functions
	if (missing != nullptr) LogJson("{\"event\":\"fsr3_error\",\"what\":\"missing %s\"}", missing);
	return missing == nullptr;
}
} // namespace

Device::~Device() {
	if (device_ != VK_NULL_HANDLE && vk_.vkDestroyDevice != nullptr) vk_.vkDestroyDevice(device_, nullptr);
	if (instance_ != VK_NULL_HANDLE && instance_vk_.vkDestroyInstance != nullptr) instance_vk_.vkDestroyInstance(instance_, nullptr);
}

uint32_t Device::LocalMemoryType(uint32_t allowed) const {
	for (uint32_t i = 0; i < memory_.memoryTypeCount; i++) {
		if ((allowed & (1u << i)) != 0 && (memory_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) return i;
	}
	return UINT32_MAX;
}

bool Device::Make(bool graphics_queue) {
	std::vector<const char*> extensions;
	if (!MakeInstance() || !FindGpu() || !FindQueue(graphics_queue) || !FindExtensions(&extensions) || !MakeDevice(extensions)) return false;
	const uint32_t driver = properties_.driverVersion;
	LogJson("{\"event\":\"fsr3_device\",\"gpu\":\"%s\",\"driver\":\"%u.%u.%u\",\"queue_family\":%u,\"queue\":\"%s\",\"asked\":\"%s\",\"timestamps\":%d}",
	        properties_.deviceName, VK_API_VERSION_MAJOR(driver), VK_API_VERSION_MINOR(driver), VK_API_VERSION_PATCH(driver), family_,
	        compute_only_ ? "compute" : "graphics", graphics_queue ? "graphics" : "compute", timestamps_ ? 1 : 0);
	return true;
}

bool Device::MakeInstance() {
	const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr;
	// FidelityFX's few calls on the physical device go through the presenter's functions (framegen/fsr3/ffxVulkanCalls.cpp), which take any
	// instance's: they have to be there.
	if (get == nullptr || VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties == nullptr) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"no Vulkan loader (presenter not started)\"}");
		return false;
	}
	const auto        create = reinterpret_cast<PFN_vkCreateInstance>(get(VK_NULL_HANDLE, "vkCreateInstance"));
	VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.pApplicationName = "kyty-fsr3-upscaler";
	app.apiVersion       = VK_API_VERSION_1_3;
	VkInstanceCreateInfo info {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	info.pApplicationInfo = &app;
	if (create == nullptr || !shortage_.Did(create(&info, nullptr, &instance_))) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"vkCreateInstance\"}");
		return false;
	}
	return AllThere(instance_vk_.Load(get, instance_));
}

bool Device::FindGpu() {
	uint32_t n = 0;
	instance_vk_.vkEnumeratePhysicalDevices(instance_, &n, nullptr);
	std::vector<VkPhysicalDevice> all(n);
	const VkResult listed = instance_vk_.vkEnumeratePhysicalDevices(instance_, &n, all.data());
	if (!shortage_.Did(listed) && listed < VK_SUCCESS) n = 0;
	all.resize(n);
	std::vector<GpuId> ids;
	for (VkPhysicalDevice gpu: all) {
		VkPhysicalDeviceProperties p {};
		instance_vk_.vkGetPhysicalDeviceProperties(gpu, &p);
		ids.push_back({p.vendorID, p.deviceID});
	}
	const auto pick = PickGpu(ids);
	if (!pick) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"no AMD GPU\"}");
		return false;
	}
	physical_ = all[*pick];
	instance_vk_.vkGetPhysicalDeviceProperties(physical_, &properties_);
	instance_vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
	return true;
}

bool Device::FindQueue(bool graphics_queue) {
	uint32_t n = 0;
	instance_vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n, nullptr);
	std::vector<VkQueueFamilyProperties> families(n);
	instance_vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n, families.data());
	std::vector<QueueKind> kinds;
	for (const auto& f: families) kinds.push_back({(f.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0, (f.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0});
	const auto pick = PickQueue(kinds, graphics_queue);
	if (!pick) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"no compute queue\"}");
		return false;
	}
	family_       = pick->family;
	compute_only_ = pick->compute_only;
	timestamps_   = families[family_].timestampValidBits != 0;
	return true;
}

// The export of the images as DMA-BUFs, which there must be, and what FidelityFX uses where the device lists it: it looks at what is available,
// not at what is enabled.
bool Device::FindExtensions(std::vector<const char*>* names) const {
	uint32_t n = 0;
	instance_vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, nullptr);
	std::vector<VkExtensionProperties> available(n);
	instance_vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, available.data());
	const auto has = [&](const char* name) {
		return std::any_of(available.begin(), available.end(), [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; });
	};
	for (const char* e: {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME}) {
		if (!has(e)) {
			LogJson("{\"event\":\"fsr3_error\",\"what\":\"missing %s\"}", e);
			return false;
		}
		names->push_back(e);
	}
	for (const char* e: {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
	                     VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
	                     VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME}) {
		if (has(e)) names->push_back(e);
	}
	return true;
}

// With every core feature the GPU has but the robust accesses, which cost time and which FidelityFX does not need.
bool Device::MakeDevice(const std::vector<const char*>& extensions) {
	VkPhysicalDeviceVulkan13Features f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
	VkPhysicalDeviceVulkan12Features f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
	VkPhysicalDeviceVulkan11Features f11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
	VkPhysicalDeviceFeatures2        features {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	features.pNext = &f11;
	f11.pNext      = &f12;
	f12.pNext      = properties_.apiVersion >= VK_API_VERSION_1_3 ? &f13 : nullptr;
	instance_vk_.vkGetPhysicalDeviceFeatures2(physical_, &features);
	features.features.robustBufferAccess = VK_FALSE;
	f13.robustImageAccess                = VK_FALSE;

	const float             priority = 1.0f;
	VkDeviceQueueCreateInfo queue {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	queue.queueFamilyIndex = family_;
	queue.queueCount       = 1;
	queue.pQueuePriorities = &priority;
	VkDeviceCreateInfo info {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	info.pNext                   = &features;
	info.queueCreateInfoCount    = 1;
	info.pQueueCreateInfos       = &queue;
	info.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
	info.ppEnabledExtensionNames = extensions.data();
	if (const VkResult r = instance_vk_.vkCreateDevice(physical_, &info, nullptr, &device_); !shortage_.Did(r)) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"vkCreateDevice\",\"result\":%d}", static_cast<int>(r));
		device_ = VK_NULL_HANDLE;
		return false;
	}
	if (!AllThere(vk_.Load(instance_vk_.vkGetDeviceProcAddr, device_))) return false;
	vk_.vkGetDeviceQueue(device_, family_, 0, &queue_);
	return true;
}

} // namespace Picture::Upscale::Fsr31
