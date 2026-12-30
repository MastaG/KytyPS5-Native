// SPDX-License-Identifier: MIT
// What both modes of the helper share (hlx_server.cpp: the upscalers; hlx_framegen.cpp: frame generation): a D3D12 shared texture as a descriptor of this system,
// and the check of the Wine whose object layout that reads. Included after d3d12.h, windows.h and vulkan.h (VK_NO_PROTOTYPES, VK_USE_PLATFORM_WIN32_KHR).
#pragma once
#include <dlfcn.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Wine 11.0 and no other. Null: it is; else the version there is.
inline const char* OtherWine() {
	using WineVersionFn = const char* (*)();
	const auto  ask     = (WineVersionFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");
	const char* version = ask ? ask() : "";
	return std::strncmp(version, "11.0", 4) != 0 || (version[4] != '\0' && version[4] != ' ' && version[4] != '-') ? version : nullptr;
}

// ---- Wine Vulkan: import the D3D12 shared buffer, export its host memory as an fd -----------------
struct WineVk {
	HMODULE                    lib {};
	PFN_vkGetInstanceProcAddr  gipa {};
	VkInstance                 instance {};
	VkPhysicalDevice           physical {};
	VkDevice                   device {};
	VkPhysicalDeviceMemoryProperties props {};
#define VKF(X)                                                                                                         \
	X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                                \
	X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice)              \
	X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkGetMemoryWin32HandlePropertiesKHR) X(vkAllocateMemory)      \
	X(vkBindImageMemory)
#define DECL(n) PFN_##n n {};
	VKF(DECL)
#undef DECL
	static void C(VkResult r, const char* w) {
		if (r != VK_SUCCESS) {
			printf("HLX_SERVER FAIL vulkan %s %d\n", w, r);
			exit(3);
		}
	}
	bool Init() {
		lib = LoadLibraryA("vulkan-1.dll");
		if (!lib) return false;
		gipa             = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
		vkCreateInstance = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
		VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
		app.apiVersion = VK_API_VERSION_1_2;
		VkInstanceCreateInfo ci {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		ci.pApplicationInfo = &app;
		C(vkCreateInstance(&ci, nullptr, &instance), "instance");
#define LOAD(n) n = (PFN_##n)gipa(instance, #n);
		VKF(LOAD)
#undef LOAD
		uint32_t n = 0;
		vkEnumeratePhysicalDevices(instance, &n, nullptr);
		std::vector<VkPhysicalDevice> devs(n);
		vkEnumeratePhysicalDevices(instance, &n, devs.data());
		for (auto d: devs) {
			VkPhysicalDeviceProperties p {};
			vkGetPhysicalDeviceProperties(d, &p);
			if (p.vendorID == 0x1002 && p.deviceID == 0x13fe) physical = d;
		}
		if (!physical) return false;
		vkGetPhysicalDeviceMemoryProperties(physical, &props);
		float                   prio = 1;
		VkDeviceQueueCreateInfo qi {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
		qi.queueCount       = 1;
		qi.pQueuePriorities = &prio;
		const char*        ext[] = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME};
		VkDeviceCreateInfo dc {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
		dc.queueCreateInfoCount    = 1;
		dc.pQueueCreateInfos       = &qi;
		dc.enabledExtensionCount   = 1;
		dc.ppEnabledExtensionNames = ext;
		C(vkCreateDevice(physical, &dc, nullptr, &device), "device");
		// Device functions through vkGetDeviceProcAddr, as the validated interop test does (an extension
		// device entry point from vkGetInstanceProcAddr overflowed the stack in winevulkan).
		auto gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
#define LOADD(n) if (auto f = gdpa(device, #n)) n = (PFN_##n)f;
		LOADD(vkCreateImage) LOADD(vkGetImageMemoryRequirements) LOADD(vkGetMemoryWin32HandlePropertiesKHR)
		LOADD(vkAllocateMemory) LOADD(vkBindImageMemory)
#undef LOADD
		return true;
	}
	// The same create parameters the validated interop test imported vkd3d-proton's shared UAV textures with.
	int ImportAndExport(HANDLE handle, VkFormat format, uint32_t w, uint32_t h, uint64_t* size) {
		VkExternalMemoryImageCreateInfo ext {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
		ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
		VkImageCreateInfo ic {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		ic.pNext       = &ext;
		ic.imageType   = VK_IMAGE_TYPE_2D;
		ic.format      = format;
		ic.extent      = {w, h, 1};
		ic.mipLevels   = 1;
		ic.arrayLayers = 1;
		ic.samples     = VK_SAMPLE_COUNT_1_BIT;
		ic.tiling      = VK_IMAGE_TILING_OPTIMAL;
		ic.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
		VkImage image {};
		C(vkCreateImage(device, &ic, nullptr, &image), "image");
		VkMemoryRequirements req {};
		vkGetImageMemoryRequirements(device, image, &req);
		VkMemoryWin32HandlePropertiesKHR hp {VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
		C(vkGetMemoryWin32HandlePropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, handle, &hp), "handle props");
		VkMemoryDedicatedAllocateInfo dedicated {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
		dedicated.image = image;
		VkExportMemoryAllocateInfo exp {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
		exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
		exp.pNext       = &dedicated;
		VkImportMemoryWin32HandleInfoKHR imp {VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
		imp.pNext      = &exp;
		imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
		imp.handle     = handle;
		uint32_t type  = UINT32_MAX;
		for (uint32_t i = 0; i < props.memoryTypeCount && type == UINT32_MAX; i++)
			if ((req.memoryTypeBits & hp.memoryTypeBits & (1u << i)) != 0 &&
			    (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0)
				type = i;
		VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		ai.pNext           = &imp;
		ai.allocationSize  = req.size;
		ai.memoryTypeIndex = type;
		VkDeviceMemory memory {};
		C(vkAllocateMemory(device, &ai, nullptr, &memory), "import");
		C(vkBindImageMemory(device, image, memory, 0), "bind");
		// Diagnostic shim for the installed Wine/Proton 11.0 ABI (include/wine/vulkan_driver.h): the
		// client device's second word points at the host device; the client memory's first word is the
		// host memory handle.
		auto  client        = reinterpret_cast<const uint64_t*>(device);
		auto  native_device = reinterpret_cast<VkDevice>(*reinterpret_cast<const uint64_t*>(client[1]));
		auto  native_memory = *reinterpret_cast<const uint64_t*>(memory);
		void* host          = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
		using HostProc      = void*(__attribute__((sysv_abi))*)(VkDevice, const char*);
		using HostGetFd     = VkResult(__attribute__((sysv_abi))*)(VkDevice, const VkMemoryGetFdInfoKHR*, int*);
		auto proc           = host ? reinterpret_cast<HostProc>(dlsym(host, "vkGetDeviceProcAddr")) : nullptr;
		auto get_fd         = proc ? reinterpret_cast<HostGetFd>(proc(native_device, "vkGetMemoryFdKHR")) : nullptr;
		if (!get_fd) return -1;
		VkMemoryGetFdInfoKHR info {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
		info.memory     = reinterpret_cast<VkDeviceMemory>(native_memory);
		info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
		int fd          = -1;
		VkResult r      = get_fd(native_device, &info, &fd);
		*size           = req.size;
		printf("HLX_SERVER export %ux%u format=%d memory_type=%u size=%llu status=%d fd=%d\n", w, h, format, type,
		       (unsigned long long)req.size, r, fd);
		return r == VK_SUCCESS ? fd : -1;
	}
};
