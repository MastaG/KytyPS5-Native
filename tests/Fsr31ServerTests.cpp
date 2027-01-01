// Kyty's own FSR 3.1 server (graphics/picture/upscale/fsr31) without a GPU: its Vulkan functions and FidelityFX are fakes that count what exists and
// fail where a test says so. Kyty's end of the connection is its own, helperLink.
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/helperLink.h"
#include "picture/check.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {
using namespace Picture;
using namespace Picture::Upscale;

// What the server has asked of the GPU. A test looks at it when the server's thread has ended.
struct Board {
	std::map<std::string, VkResult> fails; // a function that answers this, every time
	int                             late = 0; // so many waits for a fence run out before the GPU is done; -1: it never is
	std::string                     missing;  // a function that this driver does not have
	size_t                          scratch = 64; // the memory FidelityFX wants for itself
	int                             images  = -1; // so many images get their memory, no more; -1: all
	FfxErrorCode                    create = FFX_OK, dispatch = FFX_OK; // what FidelityFX answers

	std::map<std::string, int> alive; // made and not destroyed, by kind
	int                        submitted = 0, dispatched = 0;
	bool                       busy      = false; // the GPU has work
	uint64_t                   waited_ns = 0;     // in waits that ran out
	uint64_t                   last_wait_ns = 0, longest_wait_ns = 0; // of these

	VkResult Answer(const char* name) const {
		const auto it = fails.find(name);
		return it == fails.end() ? VK_SUCCESS : it->second;
	}
	void Destroys(const char* what) {
		CHECK(!busy && alive[what] > 0); // (what the GPU still works with must stay)
		alive[what]--;
	}
	[[nodiscard]] int Alive() const {
		int n = 0;
		for (const auto& [what, count]: alive) n += count;
		return n;
	}
};
Board* g_board = nullptr;

std::mutex  g_log_mutex;
std::string g_log;

template <class Handle>
VkResult Makes(const char* function, const char* what, Handle* out) {
	const VkResult r = g_board->Answer(function);
	if (r != VK_SUCCESS) return r;
	static uintptr_t next = 0x1000;
	*out                  = reinterpret_cast<Handle>(next += 0x10);
	g_board->alive[what]++;
	return VK_SUCCESS;
}

// ---- Vulkan ----
VkResult CreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* out) {
	return Makes("vkCreateInstance", "instance", out);
}
void DestroyInstance(VkInstance, const VkAllocationCallbacks*) {
	g_board->Destroys("instance");
}
VkResult EnumeratePhysicalDevices(VkInstance, uint32_t* n, VkPhysicalDevice* all) {
	*n = 1;
	if (all == nullptr) return VK_SUCCESS;
	if (const VkResult r = g_board->Answer("vkEnumeratePhysicalDevices"); r != VK_SUCCESS) return r;
	all[0] = reinterpret_cast<VkPhysicalDevice>(uintptr_t {0x10});
	return VK_SUCCESS;
}
void GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties* p) {
	CHECK(gpu != VK_NULL_HANDLE);
	*p                        = {};
	p->apiVersion             = VK_API_VERSION_1_3;
	p->vendorID               = 0x1002;
	p->deviceID               = 0x13fe;
	p->limits.timestampPeriod = 10;
}
void GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice, uint32_t* n, VkQueueFamilyProperties* all) {
	if (all != nullptr) all[0] = {VK_QUEUE_COMPUTE_BIT, 1, 64, {1, 1, 1}};
	*n = 1;
}
void GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* m) {
	*m                              = {};
	m->memoryTypeCount              = 1;
	m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}
void     GetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2*) {}
VkResult EnumerateDeviceExtensionProperties(VkPhysicalDevice, const char*, uint32_t* n, VkExtensionProperties* all) {
	if (all != nullptr) {
		std::strcpy(all[0].extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
		std::strcpy(all[1].extensionName, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
	}
	*n = 2;
	return VK_SUCCESS;
}
VkResult CreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice* out) {
	return Makes("vkCreateDevice", "device", out);
}
void DestroyDevice(VkDevice, const VkAllocationCallbacks*) {
	g_board->Destroys("device");
}
void GetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* out) {
	*out = reinterpret_cast<VkQueue>(uintptr_t {0x20});
}
VkResult CreateImage(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* out) {
	return Makes("vkCreateImage", "image", out);
}
void DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*) {
	g_board->Destroys("image");
}
void GetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements* r) {
	*r = {0x1000, 0x1000, 1};
}
VkResult AllocateMemory(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* out) {
	if (g_board->images == 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	g_board->images -= g_board->images > 0 ? 1 : 0;
	return Makes("vkAllocateMemory", "memory", out);
}
void FreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {
	g_board->Destroys("memory");
}
VkResult BindImageMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) {
	return g_board->Answer("vkBindImageMemory");
}
VkResult GetMemoryFdKHR(VkDevice, const VkMemoryGetFdInfoKHR*, int* fd) {
	if (const VkResult r = g_board->Answer("vkGetMemoryFdKHR"); r != VK_SUCCESS) return r;
	*fd = memfd_create("fsr31-test-image", MFD_CLOEXEC);
	return VK_SUCCESS;
}
VkResult CreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* out) {
	return Makes("vkCreateCommandPool", "pool", out);
}
void DestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) {
	g_board->Destroys("pool");
}
VkResult AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer* out) {
	*out = reinterpret_cast<VkCommandBuffer>(uintptr_t {0x30});
	return g_board->Answer("vkAllocateCommandBuffers");
}
VkResult CreateFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence* out) {
	return Makes("vkCreateFence", "fence", out);
}
void DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {
	g_board->Destroys("fence");
}
VkResult CreateQueryPool(VkDevice, const VkQueryPoolCreateInfo*, const VkAllocationCallbacks*, VkQueryPool* out) {
	return Makes("vkCreateQueryPool", "clock", out);
}
void DestroyQueryPool(VkDevice, VkQueryPool, const VkAllocationCallbacks*) {
	g_board->Destroys("clock");
}
VkResult GetQueryPoolResults(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void* out, VkDeviceSize, VkQueryResultFlags) {
	const uint64_t ticks[2] {100, 200100}; // of 10 ns: 2 ms
	std::memcpy(out, ticks, sizeof(ticks));
	return VK_SUCCESS;
}
VkResult ResetCommandPool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) {
	return g_board->Answer("vkResetCommandPool");
}
VkResult BeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) {
	return g_board->Answer("vkBeginCommandBuffer");
}
VkResult EndCommandBuffer(VkCommandBuffer) {
	return g_board->Answer("vkEndCommandBuffer");
}
VkResult ResetFences(VkDevice, uint32_t, const VkFence*) {
	return g_board->Answer("vkResetFences");
}
void CmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                        const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {}
void CmdWriteTimestamp(VkCommandBuffer, VkPipelineStageFlagBits, VkQueryPool, uint32_t) {}
void CmdResetQueryPool(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t) {}
VkResult QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) {
	if (const VkResult r = g_board->Answer("vkQueueSubmit"); r != VK_SUCCESS) return r;
	g_board->submitted++;
	g_board->busy = true;
	return VK_SUCCESS;
}
VkResult WaitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t limit) {
	if (g_board->late != 0) {
		g_board->late -= g_board->late > 0 ? 1 : 0;
		g_board->waited_ns += limit;
		g_board->last_wait_ns    = limit;
		g_board->longest_wait_ns = std::max(g_board->longest_wait_ns, limit);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return VK_TIMEOUT;
	}
	g_board->busy = false;
	return g_board->Answer("vkWaitForFences"); // (also a lost device is done with its work)
}
VkResult DeviceWaitIdle(VkDevice) {
	CHECK(!g_board->busy); // it has no limit: on a GPU that hangs it never comes back
	return VK_SUCCESS;
}

PFN_vkVoidFunction Find(const char* name) {
	static const std::map<std::string, PFN_vkVoidFunction> all = {
#define FAKE(n) {"vk" #n, reinterpret_cast<PFN_vkVoidFunction>(n)},
	    FAKE(CreateInstance) FAKE(DestroyInstance) FAKE(EnumeratePhysicalDevices) FAKE(GetPhysicalDeviceProperties) FAKE(GetPhysicalDeviceQueueFamilyProperties)
	    FAKE(GetPhysicalDeviceMemoryProperties) FAKE(GetPhysicalDeviceFeatures2) FAKE(EnumerateDeviceExtensionProperties) FAKE(CreateDevice) FAKE(DestroyDevice)
	    FAKE(GetDeviceQueue) FAKE(CreateImage) FAKE(DestroyImage) FAKE(GetImageMemoryRequirements) FAKE(AllocateMemory) FAKE(FreeMemory) FAKE(BindImageMemory)
	    FAKE(GetMemoryFdKHR) FAKE(CreateCommandPool) FAKE(DestroyCommandPool) FAKE(AllocateCommandBuffers) FAKE(CreateFence) FAKE(DestroyFence)
	    FAKE(CreateQueryPool) FAKE(DestroyQueryPool) FAKE(GetQueryPoolResults) FAKE(ResetCommandPool) FAKE(BeginCommandBuffer) FAKE(EndCommandBuffer)
	    FAKE(ResetFences) FAKE(CmdPipelineBarrier) FAKE(CmdWriteTimestamp) FAKE(CmdResetQueryPool) FAKE(QueueSubmit) FAKE(WaitForFences) FAKE(DeviceWaitIdle)
#undef FAKE
	};
	const auto it = all.find(name);
	return it == all.end() || g_board->missing == name ? nullptr : it->second;
}
PFN_vkVoidFunction OfDevice(VkDevice, const char* name) {
	return Find(name);
}
PFN_vkVoidFunction OfInstance(VkInstance, const char* name) {
	return std::string(name) == "vkGetDeviceProcAddr" ? reinterpret_cast<PFN_vkVoidFunction>(OfDevice) : Find(name);
}
} // namespace

// ---- FidelityFX ----
size_t ffxGetScratchMemorySizeVK(VkPhysicalDevice, size_t) {
	return g_board->scratch;
}
FfxDevice ffxGetDeviceVK(VkDeviceContext* device) {
	return device;
}
FfxErrorCode GetDeviceCapabilitiesVK(FfxInterface*, FfxDeviceCapabilities* out) {
	*out = {};
	return FFX_OK;
}
FfxErrorCode ffxGetInterfaceVK(FfxInterface* backend, FfxDevice device, void* scratch, size_t bytes, size_t) {
	backend->device = device;
	CHECK(scratch != nullptr && bytes == g_board->scratch);
	return FFX_OK;
}
FfxCommandList ffxGetCommandListVK(VkCommandBuffer command) {
	return command;
}
FfxResourceDescription ffxGetImageResourceDescriptionVK(const VkImage, const VkImageCreateInfo, FfxResourceUsage) {
	return {};
}
FfxResource ffxGetResourceVK(void*, FfxResourceDescription, const wchar_t*, FfxResourceStates) {
	return {};
}
FfxErrorCode ffxFsr3UpscalerContextCreate(FfxFsr3UpscalerContext*, const FfxFsr3UpscalerContextDescription* d) {
	CHECK(static_cast<const VkDeviceContext*>(d->backendInterface.device)->vkDevice != VK_NULL_HANDLE); // (the caller's own: it has to be there still)
	if (g_board->create == FFX_OK) g_board->alive["context"]++;
	return g_board->create;
}
FfxErrorCode ffxFsr3UpscalerContextDestroy(FfxFsr3UpscalerContext*) {
	g_board->Destroys("context");
	return FFX_OK;
}
FfxErrorCode ffxFsr3UpscalerContextGetGpuMemoryUsage(FfxFsr3UpscalerContext*, FfxEffectMemoryUsage*) {
	return FFX_OK;
}
FfxErrorCode ffxFsr3UpscalerGetSharedResourceDescriptions(FfxFsr3UpscalerContext*, FfxFsr3UpscalerSharedResourceDescriptions* d) {
	const auto of = [](FfxCreateResourceDescription& r, FfxSurfaceFormat format) {
		r.resourceDescription.format = format;
		r.resourceDescription.width = r.resourceDescription.height = 64;
	};
	of(d->dilatedDepth, FFX_SURFACE_FORMAT_R32_FLOAT);
	of(d->dilatedMotionVectors, FFX_SURFACE_FORMAT_R16G16_FLOAT);
	of(d->reconstructedPrevNearestDepth, FFX_SURFACE_FORMAT_R32_UINT);
	return FFX_OK;
}
FfxErrorCode ffxFsr3UpscalerContextDispatch(FfxFsr3UpscalerContext*, const FfxFsr3UpscalerDispatchDescription*) {
	g_board->dispatched++;
	return g_board->dispatch;
}

namespace {
ImageLayout Layout() {
	ImageLayout        l;
	constexpr uint32_t kFormats[] = {71, 22, 29, 1, 1, 71};
	for (size_t i = 0; i < Wire::kRegions; i++) l.plane[i] = {.offset = 0, .bytes = 0x1000, .w = 128, .h = 64, .bpp = 1, .pitch = 128, .format = kFormats[i]};
	l.bytes = 0x6000;
	return l;
}

// A server on a thread of its own, on a board that the test has set up.
struct Run {
	explicit Run(Board with = {}): board(std::move(with)) {
		g_board = &board;
		g_log.clear();
		LogSetSink([](const char* line) {
			std::lock_guard lock(g_log_mutex);
			g_log += std::string(line) + "\n";
		});
		VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr               = OfInstance;
		VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties = GetPhysicalDeviceMemoryProperties;
		int ends[2];
		CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) == 0);
		link   = std::make_unique<HelperLink>(OwnedFd(ends[0]), Kind::Fsr3);
		server = std::thread([this, end = ends[1]] { Fsr31::Serve(OwnedFd(end), settings); });
	}
	~Run() {
		End();
		LogSetSink(nullptr);
	}
	[[nodiscard]] LayoutAnswer LayoutOf() const { return link->Layout(Layout(), 0, {}, 5000); }
	[[nodiscard]] LayoutEnd   LaidOut() const { return LayoutOf().end; }
	[[nodiscard]] FrameAnswer Frame(uint64_t id) const {
		FrameNumbers n;
		n.render = n.output = {128, 64};
		return link->Render(id, n, [](uint64_t) {});
	}
	void End() { // Kyty closes its end, and the server ends
		link.reset();
		if (server.joinable()) server.join();
	}

	Board                       board;
	Fsr31::Settings             settings;
	std::unique_ptr<HelperLink> link;
	std::thread                 server;
};
bool Logged(const char* text) {
	std::lock_guard lock(g_log_mutex);
	return g_log.find(text) != std::string::npos;
}
} // namespace

PICTURE_TEST(Fsr31ServerServes) {
	Run run;
	CHECK(run.LaidOut() == LayoutEnd::Ok);
	for (uint64_t id = 1; id <= 3; id++) {
		const auto a = run.Frame(id);
		CHECK(a.end == FrameEnd::Ok && a.gpu_ms == 2.0f);
	}
	run.End();
	CHECK(run.board.submitted == 3 && run.board.dispatched == 3 && run.board.Alive() == 0 && !Logged("error"));
}

// A frame that takes long is answered when it is done: Kyty decides what is too late.
PICTURE_TEST(Fsr31ServerLateFrame) {
	Run run({.fails = {}, .late = 3});
	CHECK(run.LaidOut() == LayoutEnd::Ok && run.Frame(1).end == FrameEnd::Ok && run.Frame(2).end == FrameEnd::Ok);
	run.End();
	CHECK(run.board.submitted == 2 && run.board.Alive() == 0 && !Logged("error"));
}

// The device is lost: there is nothing to wait for any more.
PICTURE_TEST(Fsr31ServerLostDevice) {
	Run run({.fails = {{"vkWaitForFences", VK_ERROR_DEVICE_LOST}}});
	CHECK(run.LaidOut() == LayoutEnd::Ok && run.Frame(1).end == FrameEnd::Refused);
	run.End();
	CHECK(run.board.waited_ns == 0 && run.board.Alive() == 0 && !Logged("its memory stays"));
}

// On a GPU that hangs it ends too, within the 5 s that a stop waits for it. What the GPU was given stays, and the log says so.
PICTURE_TEST(Fsr31ServerFrameNeverEnds) {
	Run run({.fails = {}, .late = -1});
	CHECK(run.LaidOut() == LayoutEnd::Ok && run.Frame(1).end == FrameEnd::Timeout);
	run.link.reset(); // (Kyty gives it up)
	run.server.join();
	CHECK(run.board.last_wait_ns == 4'000'000'000 && run.board.longest_wait_ns + 450'000'000 < 5'000'000'000);
	CHECK(run.board.alive["image"] == 9 && run.board.alive["context"] == 1 && run.board.alive["pool"] == 1 && run.board.alive["device"] == 1);
	CHECK(Logged("the GPU is not done with the last frame"));
}

// Vulkan refuses a step of the frame: nothing half recorded goes to the GPU, and the log names the step.
PICTURE_TEST(Fsr31ServerVulkanRefuses) {
	for (const char* step: {"vkResetCommandPool", "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkResetFences", "vkQueueSubmit"}) {
		Run run({.fails = {{step, VK_ERROR_OUT_OF_HOST_MEMORY}}});
		CHECK(run.LaidOut() == LayoutEnd::Ok && run.Frame(1).end == FrameEnd::Refused);
		run.End();
		const bool begun = std::string(step) != "vkResetCommandPool" && std::string(step) != "vkBeginCommandBuffer";
		CHECK(run.board.submitted == 0 && run.board.dispatched == (begun ? 1 : 0) && run.board.Alive() == 0);
		CHECK(Logged((std::string("\"what\":\"") + step + "\",\"result\":-1}").c_str()));
	}
}

// A driver without one of the functions, or without a list of its GPUs: the layout is refused before anything is called.
PICTURE_TEST(Fsr31ServerDriverLacks) {
	for (const char* function: {"vkGetPhysicalDeviceFeatures2", "vkGetMemoryFdKHR", "vkQueueSubmit", "vkDestroyDevice", "vkDestroyInstance"}) {
		Run run({.fails = {}, .missing = function});
		CHECK(run.LaidOut() == LayoutEnd::Refused);
		run.End();
		CHECK(Logged((std::string("\"what\":\"missing ") + function + "\"").c_str()) && run.board.alive["image"] == 0);
		CHECK(run.board.Alive() == (std::string(function).starts_with("vkDestroy") ? 1 : 0));
	}
	Run run({.fails = {{"vkEnumeratePhysicalDevices", VK_ERROR_INITIALIZATION_FAILED}}});
	CHECK(run.LaidOut() == LayoutEnd::Refused);
	run.End();
	CHECK(Logged("no AMD GPU") && run.board.Alive() == 0);
}

// There is no memory for FidelityFX's own part, which is the system's: the frame fails, Kyty goes on.
PICTURE_TEST(Fsr31ServerNoScratchMemory) {
	Run run({.fails = {}, .missing = {}, .scratch = size_t {1} << 62u});
	CHECK(run.LaidOut() == LayoutEnd::Ok && run.Frame(1).end == FrameEnd::Refused);
	run.End();
	CHECK(run.board.submitted == 0 && run.board.Alive() == 0 && Logged("no memory for FidelityFX"));
}

constexpr VkResult kShort[] = {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY};

// Whatever the layout needs that there is no memory for: Kyty is told that it was memory, and is not told so when it was something else.
PICTURE_TEST(Fsr31ServerNoRoomForTheLayout) {
	for (const char* step: {"vkCreateInstance", "vkEnumeratePhysicalDevices", "vkCreateDevice", "vkCreateImage", "vkAllocateMemory", "vkBindImageMemory",
	                        "vkGetMemoryFdKHR", "vkCreateCommandPool", "vkAllocateCommandBuffers", "vkCreateFence", "vkCreateQueryPool"}) {
		const auto answer = [step](VkResult r) {
			Run  run({.fails = {{step, r}}});
			auto a = run.LayoutOf();
			run.End();
			CHECK(a.end == LayoutEnd::Refused && run.board.Alive() == 0 && Logged("\"event\":\"fsr3_layout\",\"ok\":0"));
			return a;
		};
		for (const VkResult r: kShort) CHECK(answer(r).NoRoom());
		const auto other = answer(VK_ERROR_INITIALIZATION_FAILED);
		CHECK(!other.NoRoom() && other.status == Wire::kStatusFailed);
	}
}

// The same for what the first frame needs, which is most of it, and for a later step.
PICTURE_TEST(Fsr31ServerNoRoomForAFrame) {
	const auto answer = [](Board board) {
		Run run(std::move(board));
		CHECK(run.LaidOut() == LayoutEnd::Ok);
		const auto a = run.Frame(1);
		run.End();
		CHECK(a.end == FrameEnd::Refused && run.board.Alive() == 0 && Logged(a.NoRoom() ? "\"no_room\":1}" : "\"no_room\":0}"));
		return a;
	};
	const auto with = [](auto set) {
		Board b;
		set(b);
		return b;
	};
	for (const char* step: {"vkResetCommandPool", "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkResetFences", "vkQueueSubmit"}) {
		for (const VkResult r: kShort) CHECK(answer(with([&](Board& b) { b.fails[step] = r; })).NoRoom());
		const auto other = answer(with([&](Board& b) { b.fails[step] = VK_ERROR_DEVICE_LOST; }));
		CHECK(!other.NoRoom() && other.status == Wire::kStatusFailed);
	}
	CHECK(answer(with([](Board& b) { b.scratch = size_t {1} << 62u; })).NoRoom());
	CHECK(answer(with([](Board& b) { b.images = Wire::kRegions + 1; })).NoRoom()); // FidelityFX's working images
	for (const FfxErrorCode e: {FfxErrorCode(FFX_ERROR_OUT_OF_MEMORY), FfxErrorCode(FFX_ERROR_INSUFFICIENT_MEMORY)}) {
		CHECK(answer(with([e](Board& b) { b.create = e; })).NoRoom() && answer(with([e](Board& b) { b.dispatch = e; })).NoRoom());
	}
	CHECK(!answer(with([](Board& b) { b.create = FFX_ERROR_BACKEND_API_ERROR; })).NoRoom());
	CHECK(!answer(with([](Board& b) { b.dispatch = FFX_ERROR_BACKEND_API_ERROR; })).NoRoom());
	Run waits({.fails = {{"vkWaitForFences", VK_ERROR_OUT_OF_HOST_MEMORY}}}); // (nobody knows then whether the GPU is done: its memory stays)
	CHECK(waits.LaidOut() == LayoutEnd::Ok && waits.Frame(1).NoRoom());
}
