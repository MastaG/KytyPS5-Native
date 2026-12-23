#include "graphics/picture/upscale/fsr31/server.h"

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)
#include "graphics/host_gpu/vulkanCommon.h" // VULKAN_HPP_DEFAULT_DISPATCHER: the loader the presenter opened
#include "graphics/picture/upscale/wire.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace NativeUpscaler::Fsr3 {
namespace {
using namespace Picture::Upscale::Wire;

LogFn g_log = nullptr;
void  Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void  Log(const char* fmt, ...) {
	char    buf[1024];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (g_log != nullptr) {
		g_log(buf);
	} else {
		std::fprintf(stderr, "[fsr3 upscaler] %s\n", buf);
	}
}

double NowMs() {
	timespec t {};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) * 1e-6;
}

VkFormat VkFormatOf(uint32_t gfx10) {
	switch (gfx10) {
		case 1: return VK_FORMAT_R8_UNORM;
		case 13: return VK_FORMAT_R16_SFLOAT;
		case 22: return VK_FORMAT_R32_SFLOAT;
		case 29: return VK_FORMAT_R16G16_SFLOAT;
		case 36: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
		case 71: return VK_FORMAT_R16G16B16A16_SFLOAT;
		default: return VK_FORMAT_UNDEFINED; // the HLX helper's list: each further encoding needs its own check
	}
}

// ---- Vulkan: a device of its own ------------------------------------------------------------------------------
#define KYTY_FSR3_VK_INSTANCE(X)                                                                                       \
	X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                                \
	X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFeatures2) \
	X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define KYTY_FSR3_VK_DEVICE(X)                                                                                         \
	X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateImage) X(vkDestroyImage)                      \
	X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkGetMemoryFdKHR)       \
	X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers)                   \
	X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdWriteTimestamp)                       \
	X(vkCmdResetQueryPool) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkQueueSubmit)        \
	X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences)

struct Vk {
	VkInstance       instance = VK_NULL_HANDLE;
	VkPhysicalDevice physical = VK_NULL_HANDLE;
	VkDevice         device   = VK_NULL_HANDLE;
	VkQueue          queue    = VK_NULL_HANDLE;
	uint32_t         family   = 0;
	bool             compute  = false; // a compute-only family
	bool             timestamps = false;
	double           tick_ns    = 1.0;
	VkPhysicalDeviceMemoryProperties memory {};
#define KYTY_FSR3_DECL(n) PFN_##n n = nullptr;
	KYTY_FSR3_VK_INSTANCE(KYTY_FSR3_DECL)
	KYTY_FSR3_VK_DEVICE(KYTY_FSR3_DECL)
#undef KYTY_FSR3_DECL

	bool Create() {
		auto gipa = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr;
		// (The FidelityFX backend's instance-level calls use the presenter's dispatcher: it must be set up.)
		if (gipa == nullptr || VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties == nullptr) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"no Vulkan loader (presenter not started)\"}");
			return false;
		}
		auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
		VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
		app.pApplicationName = "kyty-fsr3-upscaler";
		app.apiVersion       = VK_API_VERSION_1_3;
		VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		ici.pApplicationInfo = &app;
		if (create_instance == nullptr || create_instance(&ici, nullptr, &instance) != VK_SUCCESS) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"vkCreateInstance\"}");
			return false;
		}
#define KYTY_FSR3_LOADI(n) n = reinterpret_cast<PFN_##n>(gipa(instance, #n));
		KYTY_FSR3_VK_INSTANCE(KYTY_FSR3_LOADI)
#undef KYTY_FSR3_LOADI
		uint32_t n = 0;
		vkEnumeratePhysicalDevices(instance, &n, nullptr);
		std::vector<VkPhysicalDevice> all(n);
		vkEnumeratePhysicalDevices(instance, &n, all.data());
		for (auto d: all) { // the BC-250 (the native path's GPU), else the first AMD one
			VkPhysicalDeviceProperties p {};
			vkGetPhysicalDeviceProperties(d, &p);
			if (p.vendorID == 0x1002 && (physical == VK_NULL_HANDLE || p.deviceID == 0x13fe)) physical = d;
		}
		if (physical == VK_NULL_HANDLE) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"no AMD GPU\"}");
			return false;
		}
		VkPhysicalDeviceProperties props {};
		vkGetPhysicalDeviceProperties(physical, &props);
		tick_ns = props.limits.timestampPeriod;
		vkGetPhysicalDeviceMemoryProperties(physical, &memory);

		// The queue: compute-only by default (an amdgpu compute ring, not the graphics ring the title's native stream
		// is on; the HLX helper measured 1.1-1.3 ms a frame of waiting behind the title on the direct queue,
		// KYTY_HLX_QUEUE). KYTY_FSR3_QUEUE=graphics: the universal family.
		static const bool want_graphics = [] {
			const char* v = std::getenv("KYTY_FSR3_QUEUE");
			return v != nullptr && std::strcmp(v, "graphics") == 0;
		}();
		uint32_t qn = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(physical, &qn, nullptr);
		std::vector<VkQueueFamilyProperties> qf(qn);
		vkGetPhysicalDeviceQueueFamilyProperties(physical, &qn, qf.data());
		int universal = -1, compute_only = -1;
		for (uint32_t i = 0; i < qn; i++) {
			const bool c = (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0, g = (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
			if (c && g && universal < 0) universal = static_cast<int>(i);
			if (c && !g && compute_only < 0) compute_only = static_cast<int>(i);
		}
		const int pick = !want_graphics && compute_only >= 0 ? compute_only : universal;
		if (pick < 0) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"no compute queue\"}");
			return false;
		}
		family     = static_cast<uint32_t>(pick);
		compute    = pick == compute_only;
		timestamps = qf[family].timestampValidBits != 0;

		// Extensions: the DMA-BUF export, and those the FidelityFX backend uses when the device lists them (it checks
		// what is available, not what is enabled).
		uint32_t en = 0;
		vkEnumerateDeviceExtensionProperties(physical, nullptr, &en, nullptr);
		std::vector<VkExtensionProperties> avail(en);
		vkEnumerateDeviceExtensionProperties(physical, nullptr, &en, avail.data());
		auto has = [&](const char* name) {
			return std::any_of(avail.begin(), avail.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
		};
		std::vector<const char*> ext;
		for (const char* e: {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME}) {
			if (!has(e)) {
				Log("{\"event\":\"fsr3_error\",\"what\":\"missing %s\"}", e);
				return false;
			}
			ext.push_back(e);
		}
		for (const char* e: {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
		                     VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
		                     VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME}) {
			if (has(e)) ext.push_back(e);
		}
		// Every core feature the device has, except the robustness ones (they cost time and FidelityFX does not need them).
		VkPhysicalDeviceVulkan13Features f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
		VkPhysicalDeviceVulkan12Features f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
		VkPhysicalDeviceVulkan11Features f11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
		VkPhysicalDeviceFeatures2        f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
		f2.pNext  = &f11;
		f11.pNext = &f12;
		f12.pNext = props.apiVersion >= VK_API_VERSION_1_3 ? &f13 : nullptr;
		vkGetPhysicalDeviceFeatures2(physical, &f2);
		f2.features.robustBufferAccess = VK_FALSE;
		f13.robustImageAccess          = VK_FALSE;
		float                   priority = 1.0f;
		VkDeviceQueueCreateInfo qci {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
		qci.queueFamilyIndex = family;
		qci.queueCount       = 1;
		qci.pQueuePriorities = &priority;
		VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
		dci.pNext                   = &f2;
		dci.queueCreateInfoCount    = 1;
		dci.pQueueCreateInfos       = &qci;
		dci.enabledExtensionCount   = static_cast<uint32_t>(ext.size());
		dci.ppEnabledExtensionNames = ext.data();
		if (const VkResult r = vkCreateDevice(physical, &dci, nullptr, &device); r != VK_SUCCESS) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"vkCreateDevice\",\"result\":%d}", static_cast<int>(r));
			device = VK_NULL_HANDLE;
			return false;
		}
#define KYTY_FSR3_LOADD(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(device, #n));
		KYTY_FSR3_VK_DEVICE(KYTY_FSR3_LOADD)
#undef KYTY_FSR3_LOADD
		vkGetDeviceQueue(device, family, 0, &queue);
		Log("{\"event\":\"fsr3_device\",\"gpu\":\"%s\",\"driver\":\"%u.%u.%u\",\"queue_family\":%u,\"queue\":\"%s\",\"timestamps\":%d}",
		    props.deviceName, VK_API_VERSION_MAJOR(props.driverVersion), VK_API_VERSION_MINOR(props.driverVersion),
		    VK_API_VERSION_PATCH(props.driverVersion), family, compute ? "compute" : "graphics", timestamps ? 1 : 0);
		return true;
	}
	uint32_t DeviceLocalType(uint32_t bits) const {
		for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
			if ((bits & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) return i;
		}
		return UINT32_MAX;
	}
	void Destroy() {
		if (device != VK_NULL_HANDLE) {
			vkDestroyDevice(device, nullptr);
			device = VK_NULL_HANDLE;
		}
		if (instance != VK_NULL_HANDLE) {
			vkDestroyInstance(instance, nullptr);
			instance = VK_NULL_HANDLE;
		}
	}
};

// One shared texture: an optimal-tiled image with its own exportable allocation. RADV writes its image descriptor
// into the BO's metadata (dedicated, exportable, one plane, colour, single sample), which Picture::Gpu::ImportImage builds the
// native T# from; an exported (shareable) image gets no DCC, which ImportImage also checks.
struct Texture {
	VkImage           image  = VK_NULL_HANDLE;
	VkDeviceMemory    memory = VK_NULL_HANDLE;
	VkImageCreateInfo info {};
	uint64_t          size = 0;
};

// An image for FSR 3.1 in GENERAL. With fd: exportable (dedicated, OPAQUE_FD) and *fd its handle; without: this
// device's only (FSR 3.1's shared resources).
bool CreateImage(Vk& vk, VkFormat format, uint32_t gfx10, uint32_t w, uint32_t h, Texture* t, int* fd) {
	if (format == VK_FORMAT_UNDEFINED || w == 0 || h == 0) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"texture format\",\"format\":%u,\"size\":[%u,%u]}", gfx10, w, h);
		return false;
	}
	VkExternalMemoryImageCreateInfo ext {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	ext.handleTypes     = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	t->info             = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	t->info.imageType   = VK_IMAGE_TYPE_2D;
	t->info.format      = format;
	t->info.extent      = {w, h, 1};
	t->info.mipLevels   = 1;
	t->info.arrayLayers = 1;
	t->info.samples     = VK_SAMPLE_COUNT_1_BIT;
	t->info.tiling      = VK_IMAGE_TILING_OPTIMAL;
	t->info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
	VkImageCreateInfo ci = t->info;
	ci.pNext             = fd != nullptr ? &ext : nullptr;
	if (vk.vkCreateImage(vk.device, &ci, nullptr, &t->image) != VK_SUCCESS) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"vkCreateImage\",\"format\":%u,\"size\":[%u,%u]}", gfx10, w, h);
		return false;
	}
	VkMemoryRequirements req {};
	vk.vkGetImageMemoryRequirements(vk.device, t->image, &req);
	VkMemoryDedicatedAllocateInfo dedicated {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	dedicated.image = t->image;
	VkExportMemoryAllocateInfo exp {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
	exp.pNext       = &dedicated;
	exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.pNext           = fd != nullptr ? static_cast<void*>(&exp) : nullptr;
	ai.allocationSize  = req.size;
	ai.memoryTypeIndex = vk.DeviceLocalType(req.memoryTypeBits);
	if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(vk.device, &ai, nullptr, &t->memory) != VK_SUCCESS ||
	    vk.vkBindImageMemory(vk.device, t->image, t->memory, 0) != VK_SUCCESS) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"texture memory\",\"bytes\":%llu}", static_cast<unsigned long long>(req.size));
		return false;
	}
	t->size = req.size;
	if (fd == nullptr) return true;
	// (RADV exports both handle types as a DMA-BUF of the BO: what DRM_IOCTL_PRIME_FD_TO_HANDLE imports.)
	VkMemoryGetFdInfoKHR gi {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
	gi.memory     = t->memory;
	gi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	*fd           = -1;
	if (vk.vkGetMemoryFdKHR(vk.device, &gi, fd) != VK_SUCCESS || *fd < 0) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"vkGetMemoryFdKHR\"}");
		return false;
	}
	return true;
}

bool CreateTexture(Vk& vk, uint32_t gfx10, uint32_t w, uint32_t h, Texture* t, int* fd) {
	return CreateImage(vk, VkFormatOf(gfx10), gfx10, w, h, t, fd);
}

void DestroyTexture(Vk& vk, Texture& t) {
	if (t.image != VK_NULL_HANDLE) vk.vkDestroyImage(vk.device, t.image, nullptr);
	if (t.memory != VK_NULL_HANDLE) vk.vkFreeMemory(vk.device, t.memory, nullptr);
	t = {};
}

// FidelityFX's messages (the first few of each kind).
void OnMessage(FfxMsgType type, const wchar_t* message) {
	static std::atomic<int> told {0};
	if (told.fetch_add(1) >= 16) return;
	char text[512] {};
	std::wcstombs(text, message != nullptr ? message : L"", sizeof(text) - 1);
	for (char& c: text) {
		if (c == '"' || c == '\\' || (c != 0 && c < 0x20)) c = '\'';
	}
	Log("{\"event\":\"fsr3_message\",\"type\":\"%s\",\"text\":\"%s\"}", type == FFX_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

struct AlignedFree {
	void operator()(void* p) const { std::free(p); }
};

// ---- The server: one thread, one connection ------------------------------------------------------------------
class Server {
public:
	explicit Server(int fd): m_fd(fd) {}
	~Server() { Teardown(); }
	void Run();

private:
	bool Layout();
	bool EnsureContext();
	int  Frame(const WireFrame& f, WireDone* d);
	void Teardown();

	int                                    m_fd = -1;
	WireLayout                             m_layout {};
	Vk                                     m_vk;
	Texture                                m_tex[kRegions];
	// FSR 3.1's shared resources (dilated depth, dilated motion vectors, reconstructed previous nearest depth): the
	// caller allocates them (ffxFsr3UpscalerGetSharedResourceDescriptions) and passes them with every dispatch.
	static constexpr uint32_t              kShared = 3;
	Texture                                m_shared[kShared];
	VkCommandPool                          m_pool  = VK_NULL_HANDLE;
	VkCommandBuffer                        m_cmd   = VK_NULL_HANDLE;
	VkFence                                m_fence = VK_NULL_HANDLE;
	VkQueryPool                            m_queries = VK_NULL_HANDLE;
	std::unique_ptr<void, AlignedFree>     m_scratch;
	FfxInterface                           m_backend {};
	alignas(64) FfxFsr3UpscalerContext     m_ctx {};
	bool                                   m_ctx_ok = false;
	bool                                   m_layouts_set = false; // the textures in GENERAL
	FILE*                                  m_csv = nullptr;
	// GPU time of the dispatch over a window of frames, for the log.
	std::vector<float>                     m_window;
	uint64_t                               m_frames = 0;
};

bool Server::Layout() {
	ssize_t got;
	do {
		got = recv(m_fd, &m_layout, sizeof(m_layout), 0);
	} while (got < 0 && errno == EINTR);
	if (got != sizeof(m_layout) || m_layout.magic != kLayoutMagic || m_layout.count != kRegions) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"layout\",\"got\":%zd}", got);
		return false;
	}
	WireLayoutReply rep {kLayoutMagic, 0, {}};
	int             fds[kRegions] = {-1, -1, -1, -1, -1, -1};
	bool            ok            = m_vk.Create();
	for (uint32_t i = 0; i < kRegions && ok; i++) {
		ok = CreateTexture(m_vk, m_layout.r[i].format, m_layout.r[i].w, m_layout.r[i].h, &m_tex[i], &fds[i]);
		rep.size[i] = m_tex[i].size;
	}
	rep.status = ok ? 0 : -1;
	iovec  io {&rep, sizeof(rep)};
	char   ctl[CMSG_SPACE(sizeof(int) * kRegions)] {};
	msghdr m {};
	m.msg_iov    = &io;
	m.msg_iovlen = 1;
	if (ok) {
		m.msg_control    = ctl;
		m.msg_controllen = sizeof(ctl);
		auto* c          = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(int) * kRegions);
		std::memcpy(CMSG_DATA(c), fds, sizeof(fds));
	}
	const bool sent = sendmsg(m_fd, &m, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(rep));
	for (int fd: fds) {
		if (fd >= 0) close(fd); // the receiver holds its own references
	}
	Log("{\"event\":\"fsr3_layout\",\"ok\":%d,\"flags\":\"0x%x\",\"color\":[%u,%u,%u],\"depth\":[%u,%u,%u],\"motion\":[%u,%u,%u],"
	    "\"output\":[%u,%u,%u]}",
	    ok && sent ? 1 : 0, m_layout.flags, m_layout.r[kColor].w, m_layout.r[kColor].h, m_layout.r[kColor].format, m_layout.r[kDepth].w,
	    m_layout.r[kDepth].h, m_layout.r[kDepth].format, m_layout.r[kMotion].w, m_layout.r[kMotion].h, m_layout.r[kMotion].format,
	    m_layout.r[kOutput].w, m_layout.r[kOutput].h, m_layout.r[kOutput].format);
	if (!ok || !sent) return false;

	VkCommandPoolCreateInfo pci {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pci.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pci.queueFamilyIndex = m_vk.family;
	VkCommandBufferAllocateInfo cai {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = 1;
	VkFenceCreateInfo fci {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	VkQueryPoolCreateInfo qci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
	qci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
	qci.queryCount = 2;
	if (m_vk.vkCreateCommandPool(m_vk.device, &pci, nullptr, &m_pool) != VK_SUCCESS ||
	    (cai.commandPool = m_pool, m_vk.vkAllocateCommandBuffers(m_vk.device, &cai, &m_cmd) != VK_SUCCESS) ||
	    m_vk.vkCreateFence(m_vk.device, &fci, nullptr, &m_fence) != VK_SUCCESS ||
	    (m_vk.timestamps && m_vk.vkCreateQueryPool(m_vk.device, &qci, nullptr, &m_queries) != VK_SUCCESS)) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"command objects\"}");
		return false;
	}
	if (const char* p = std::getenv("KYTY_FSR3_TIMING_CSV"); p != nullptr && p[0] != 0) { // diagnostic: one line a frame
		m_csv = std::fopen(p, "a");
		if (m_csv != nullptr) std::fprintf(m_csv, "id,render_w,render_h,output_w,output_h,reset,sharpen,gpu_ms,cpu_ms\n");
	}
	return true;
}

// The FSR 3.1 context, at the layout's maximum sizes, created by the first frame (its pipelines: ~a second once).
bool Server::EnsureContext() {
	if (m_ctx_ok) return true;
	const size_t scratch = ffxGetScratchMemorySizeVK(m_vk.physical, FFX_FSR3UPSCALER_CONTEXT_COUNT);
	m_scratch.reset(std::aligned_alloc(64, (scratch + 63) & ~size_t {63}));
	std::memset(m_scratch.get(), 0, scratch);
	VkDeviceContext dc {m_vk.device, m_vk.physical, m_vk.vkGetDeviceProcAddr};
	if (ffxGetInterfaceVK(&m_backend, ffxGetDeviceVK(&dc), m_scratch.get(), scratch, FFX_FSR3UPSCALER_CONTEXT_COUNT) != FFX_OK) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"ffxGetInterfaceVK\"}");
		return false;
	}
	FfxFsr3UpscalerContextDescription cd {};
	// The layout's flags are the FidelityFX API's (FFX_UPSCALE_ENABLE_*); bits 0..6 (HDR, display-size vectors, jitter
	// cancellation, inverted depth, infinite depth, auto exposure, dynamic resolution) are FSR3's own.
	cd.flags            = m_layout.flags & 0x7fu;
	cd.maxRenderSize    = {m_layout.r[kColor].w, m_layout.r[kColor].h};
	cd.maxUpscaleSize   = {m_layout.r[kOutput].w, m_layout.r[kOutput].h};
	cd.fpMessage        = OnMessage;
	cd.backendInterface = m_backend;
	const double         t0 = NowMs();
	const FfxErrorCode   e  = ffxFsr3UpscalerContextCreate(&m_ctx, &cd);
	FfxEffectMemoryUsage mu {};
	if (e == FFX_OK) ffxFsr3UpscalerContextGetGpuMemoryUsage(&m_ctx, &mu);
	Log("{\"event\":\"fsr3_context\",\"status\":%d,\"version\":\"%d.%d.%d\",\"flags\":\"0x%x\",\"max_render\":[%u,%u],\"output\":[%u,%u],"
	    "\"memory_mib\":%.1f,\"aliasable_mib\":%.1f,\"ms\":%.1f}",
	    static_cast<int>(e), FFX_FSR3UPSCALER_VERSION_MAJOR, FFX_FSR3UPSCALER_VERSION_MINOR, FFX_FSR3UPSCALER_VERSION_PATCH, cd.flags,
	    cd.maxRenderSize.width, cd.maxRenderSize.height, cd.maxUpscaleSize.width, cd.maxUpscaleSize.height,
	    static_cast<double>(mu.totalUsageInBytes) / 1048576.0, static_cast<double>(mu.aliasableUsageInBytes) / 1048576.0, NowMs() - t0);
	m_ctx_ok = e == FFX_OK;
	if (!m_ctx_ok) return false;
	FfxFsr3UpscalerSharedResourceDescriptions sd {};
	if (ffxFsr3UpscalerGetSharedResourceDescriptions(&m_ctx, &sd) != FFX_OK) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"shared resource descriptions\"}");
		ffxFsr3UpscalerContextDestroy(&m_ctx);
		return m_ctx_ok = false;
	}
	const FfxCreateResourceDescription* descs[kShared] = {&sd.dilatedDepth, &sd.dilatedMotionVectors, &sd.reconstructedPrevNearestDepth};
	uint64_t bytes = 0;
	for (uint32_t i = 0; i < kShared; i++) {
		const auto& rd = descs[i]->resourceDescription;
		const VkFormat f = rd.format == FFX_SURFACE_FORMAT_R32_FLOAT      ? VK_FORMAT_R32_SFLOAT
		                   : rd.format == FFX_SURFACE_FORMAT_R16G16_FLOAT ? VK_FORMAT_R16G16_SFLOAT
		                   : rd.format == FFX_SURFACE_FORMAT_R32_UINT     ? VK_FORMAT_R32_UINT
		                                                                  : VK_FORMAT_UNDEFINED;
		if (!CreateImage(m_vk, f, 1000 + static_cast<uint32_t>(rd.format), rd.width, rd.height, &m_shared[i], nullptr)) {
			ffxFsr3UpscalerContextDestroy(&m_ctx); // (the images made so far go in Teardown)
			return m_ctx_ok = false;
		}
		bytes += m_shared[i].size;
	}
	Log("{\"event\":\"fsr3_shared\",\"mib\":%.1f}", static_cast<double>(bytes) / 1048576.0);
	return true;
}

// One frame: FSR 3.1 over the six textures the native copies have filled, on this device's queue, waited for.
// Returns 0, or why not (the Done status is -1 then: Kyty keeps the title's own output for that frame and stops FSR 3.1).
int Server::Frame(const WireFrame& f, WireDone* d) {
	if (f.rw == 0 || f.rh == 0 || f.rw > m_layout.r[kColor].w || f.rh > m_layout.r[kColor].h || f.ow == 0 || f.oh == 0 ||
	    f.ow > m_layout.r[kOutput].w || f.oh > m_layout.r[kOutput].h) {
		return 1;
	}
	if (!EnsureContext()) return 2;
	const double c0 = NowMs();
	m_vk.vkResetCommandPool(m_vk.device, m_pool, 0);
	VkCommandBufferBeginInfo bi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	m_vk.vkBeginCommandBuffer(m_cmd, &bi);
	// The textures stay in GENERAL: the native copies read and write their memory directly, and without compression
	// (shareable images get none) a layout is only a name. FidelityFX moves its inputs to its read state and back.
	if (!m_layouts_set) {
		VkImageMemoryBarrier b[kRegions + kShared] {};
		for (uint32_t i = 0; i < kRegions + kShared; i++) {
			b[i]                  = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			b[i].dstAccessMask    = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			b[i].oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
			b[i].newLayout        = VK_IMAGE_LAYOUT_GENERAL;
			b[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b[i].image            = i < kRegions ? m_tex[i].image : m_shared[i - kRegions].image;
			b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		}
		m_vk.vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
		                          kRegions + kShared, b);
		m_layouts_set = true;
	}
	if (m_queries != VK_NULL_HANDLE) {
		m_vk.vkCmdResetQueryPool(m_cmd, m_queries, 0, 2);
		m_vk.vkCmdWriteTimestamp(m_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_queries, 0);
	}
	auto image = [&](const Texture& t, const wchar_t* name, bool written) {
		const auto desc = ffxGetImageResourceDescriptionVK(t.image, t.info, written ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY);
		return ffxGetResourceVK(reinterpret_cast<void*>(t.image), desc, name, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	};
	auto res = [&](uint32_t i, const wchar_t* name, bool written) { return image(m_tex[i], name, written); };
	FfxFsr3UpscalerDispatchDescription dd {};
	dd.commandList                = ffxGetCommandListVK(m_cmd);
	dd.color                      = res(kColor, L"FSR3_InputColor", false);
	dd.depth                      = res(kDepth, L"FSR3_InputDepth", false);
	dd.motionVectors              = res(kMotion, L"FSR3_InputMotionVectors", false);
	dd.reactive                   = res(kReactive, L"FSR3_InputReactiveMap", false);
	dd.transparencyAndComposition = res(kComposition, L"FSR3_TransparencyAndCompositionMap", false);
	dd.output                     = res(kOutput, L"FSR3_UpscaledOutput", true);
	dd.dilatedDepth                  = image(m_shared[0], L"FSR3_DilatedDepth", true);
	dd.dilatedMotionVectors          = image(m_shared[1], L"FSR3_DilatedMotionVectors", true);
	dd.reconstructedPrevNearestDepth = image(m_shared[2], L"FSR3_ReconstructedPrevNearestDepth", true);
	// (exposure: none, as for HLX: FSR3's default exposure with the title's pre-exposure.)
	dd.jitterOffset      = {f.jitter[0], f.jitter[1]};
	dd.motionVectorScale = {f.mv_scale[0], f.mv_scale[1]};
	dd.renderSize        = {f.rw, f.rh};
	dd.upscaleSize       = {f.ow, f.oh};
	dd.frameTimeDelta    = f.frame_ms;
	dd.preExposure       = f.pre_exposure > 0 ? f.pre_exposure : 1.0f;
	dd.reset             = f.reset != 0;
	// The title's camera when plausible, else the values the HLX helper uses (FSR uses them for heuristics only).
	const bool cam = std::isfinite(f.camera_near) && std::isfinite(f.camera_far) && f.camera_near > 0 && f.camera_far > 0 && f.fov_y > 0 &&
	                 f.fov_y < 3.14159f;
	dd.cameraNear              = cam ? f.camera_near : 1e30f;
	dd.cameraFar               = cam ? f.camera_far : 0.1f;
	dd.cameraFovAngleVertical  = cam ? f.fov_y : 1.0f;
	dd.viewSpaceToMetersFactor = cam && std::isfinite(f.meters_per_unit) && f.meters_per_unit > 0 ? f.meters_per_unit : 1.0f;
	dd.enableSharpening        = f.sharpen != 0 && f.sharpness >= 0 && f.sharpness <= 1;
	dd.sharpness               = dd.enableSharpening ? f.sharpness : 0.0f;
	if (m_frames == 0) {
		Log("{\"event\":\"fsr3_camera\",\"camera\":\"%s\",\"near\":%g,\"far\":%g,\"fov\":%g,\"meters\":%g,\"sharpen\":%d,\"sharpness\":%g}",
		    cam ? "title" : "default", dd.cameraNear, dd.cameraFar, dd.cameraFovAngleVertical, dd.viewSpaceToMetersFactor,
		    dd.enableSharpening ? 1 : 0, dd.sharpness);
	}
	const FfxErrorCode e = ffxFsr3UpscalerContextDispatch(&m_ctx, &dd);
	if (m_queries != VK_NULL_HANDLE) m_vk.vkCmdWriteTimestamp(m_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queries, 1);
	m_vk.vkEndCommandBuffer(m_cmd);
	if (e != FFX_OK) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"dispatch\",\"status\":%d,\"invocation\":%llu}", static_cast<int>(e),
		    static_cast<unsigned long long>(f.id));
		return 3;
	}
	VkSubmitInfo si {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers    = &m_cmd;
	m_vk.vkResetFences(m_vk.device, 1, &m_fence);
	if (m_vk.vkQueueSubmit(m_vk.queue, 1, &si, m_fence) != VK_SUCCESS) return 4;
	// 0.45 s: inside the 0.5 s Kyty waits for a reply (the first frame of a context gets 15 s there, and its pipelines
	// are created before this point, in EnsureContext and the dispatch's recording).
	if (const VkResult w = m_vk.vkWaitForFences(m_vk.device, 1, &m_fence, VK_TRUE, 450'000'000ull); w != VK_SUCCESS) {
		Log("{\"event\":\"fsr3_error\",\"what\":\"fence\",\"result\":%d,\"invocation\":%llu}", static_cast<int>(w),
		    static_cast<unsigned long long>(f.id));
		return 5;
	}
	uint64_t ts[2] {};
	if (m_queries != VK_NULL_HANDLE &&
	    m_vk.vkGetQueryPoolResults(m_vk.device, m_queries, 0, 2, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
	    ts[1] >= ts[0]) {
		d->gpu_ms_total = d->gpu_ms_hlx = static_cast<float>(static_cast<double>(ts[1] - ts[0]) * m_vk.tick_ns * 1e-6);
	}
	d->cpu_ms = static_cast<float>(NowMs() - c0);
	if (m_csv != nullptr) {
		std::fprintf(m_csv, "%llu,%u,%u,%u,%u,%u,%d,%.4f,%.4f\n", static_cast<unsigned long long>(f.id), f.rw, f.rh, f.ow, f.oh, f.reset,
		             dd.enableSharpening ? 1 : 0, static_cast<double>(d->gpu_ms_hlx), static_cast<double>(d->cpu_ms));
		if (m_frames % 60 == 0) std::fflush(m_csv);
	}
	// Every 600 frames: the window's GPU time of the dispatch (mean, median, 95th percentile, max).
	m_window.push_back(d->gpu_ms_hlx);
	if (m_window.size() >= 600 || m_frames == 3) {
		std::vector<float> s = m_window;
		std::sort(s.begin(), s.end());
		double sum = 0;
		for (float v: s) sum += v;
		Log("{\"event\":\"fsr3_timing\",\"invocation\":%llu,\"frames\":%zu,\"render\":[%u,%u],\"output\":[%u,%u],\"gpu_ms_mean\":%.3f,"
		    "\"gpu_ms_p50\":%.3f,\"gpu_ms_p95\":%.3f,\"gpu_ms_max\":%.3f,\"sharpen\":%d}",
		    static_cast<unsigned long long>(f.id), s.size(), f.rw, f.rh, f.ow, f.oh, sum / static_cast<double>(s.size()),
		    static_cast<double>(s[s.size() / 2]), static_cast<double>(s[std::min(s.size() - 1, s.size() * 95 / 100)]),
		    static_cast<double>(s.back()), dd.enableSharpening ? 1 : 0);
		m_window.clear();
	}
	m_frames++;
	return 0;
}

void Server::Run() {
	if (!Layout()) return;
	for (;;) {
		WireFrame f {};
		ssize_t   got;
		do {
			got = recv(m_fd, &f, sizeof(f), 0);
		} while (got < 0 && errno == EINTR);
		if (got == 0) break; // Kyty closed its end
		if (got != static_cast<ssize_t>(sizeof(f)) || f.magic != kFrameMagic) {
			Log("{\"event\":\"fsr3_error\",\"what\":\"frame message\",\"got\":%zd}", got);
			break;
		}
		WireDone   done {kDoneMagic, 0, f.id, 0, 0, 0, 0};
		const int  why = Frame(f, &done);
		done.status    = why == 0 ? 0 : -1;
		if (why != 0) Log("{\"event\":\"fsr3_frame_failed\",\"invocation\":%llu,\"why\":%d}", static_cast<unsigned long long>(f.id), why);
		ssize_t sent;
		do {
			sent = send(m_fd, &done, sizeof(done), MSG_NOSIGNAL);
		} while (sent < 0 && errno == EINTR);
		if (sent != static_cast<ssize_t>(sizeof(done)) || why != 0) break;
	}
}

void Server::Teardown() {
	if (m_vk.device != VK_NULL_HANDLE) m_vk.vkDeviceWaitIdle(m_vk.device);
	if (m_ctx_ok) {
		ffxFsr3UpscalerContextDestroy(&m_ctx);
		m_ctx_ok = false;
	}
	if (m_vk.device != VK_NULL_HANDLE) {
		if (m_queries != VK_NULL_HANDLE) m_vk.vkDestroyQueryPool(m_vk.device, m_queries, nullptr);
		if (m_fence != VK_NULL_HANDLE) m_vk.vkDestroyFence(m_vk.device, m_fence, nullptr);
		if (m_pool != VK_NULL_HANDLE) m_vk.vkDestroyCommandPool(m_vk.device, m_pool, nullptr);
		for (auto& t: m_tex) DestroyTexture(m_vk, t);
		for (auto& t: m_shared) DestroyTexture(m_vk, t);
	}
	m_queries = VK_NULL_HANDLE;
	m_fence   = VK_NULL_HANDLE;
	m_pool    = VK_NULL_HANDLE;
	m_vk.Destroy();
	m_scratch.reset();
	if (m_csv != nullptr) {
		std::fclose(m_csv);
		m_csv = nullptr;
	}
	if (m_fd >= 0) {
		close(m_fd);
		m_fd = -1;
	}
}

std::mutex              g_mutex;
std::condition_variable g_cv;
std::thread             g_thread;
std::shared_ptr<bool>   g_alive; // (g_mutex) this server's own: a detached earlier one that ends late must not end the next one's

} // namespace

int Start(LogFn log) {
	Join(5.0); // a previous server (a switch back and forth) has gone first
	int sv[2] {-1, -1};
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
		return -1;
	}
	g_log = log;
	const auto alive = std::make_shared<bool>(true);
	{
		std::lock_guard lock(g_mutex);
		g_alive = alive;
	}
	const int server_fd = sv[1];
	g_thread            = std::thread([server_fd, alive] {
        pthread_setname_np(pthread_self(), "kyty_fsr3");
        {
            Server s(server_fd);
            s.Run();
        } // (its destructor releases the context, the textures and the device)
        Log("{\"event\":\"fsr3_stopped\"}");
        std::lock_guard lock(g_mutex);
        *alive = false;
        g_cv.notify_all();
    });
	return sv[0];
}

bool Join(double timeout_s) {
	if (!g_thread.joinable()) return true;
	std::unique_lock lock(g_mutex);
	const bool       done = g_cv.wait_for(lock, std::chrono::duration<double>(timeout_s), [] { return g_alive == nullptr || !*g_alive; });
	lock.unlock();
	if (done) {
		g_thread.join();
	} else {
		Log("{\"event\":\"fsr3_error\",\"what\":\"server did not stop\",\"timeout_s\":%.1f}", timeout_s);
		g_thread.detach();
	}
	return done;
}

} // namespace NativeUpscaler::Fsr3

#else

namespace NativeUpscaler::Fsr3 {
int  Start(LogFn) { return -1; }
bool Join(double) { return true; }
} // namespace NativeUpscaler::Fsr3

#endif
