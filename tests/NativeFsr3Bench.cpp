// native_fsr3_bench: GPU time of the in-process FSR 3.1 upscaler (graphics/native_gpu/nativeFsr3.cpp) on synthetic
// frames, without a game. It plays Kyty's part of the wire protocol (upscaler/hlxWire.h): the layout, then one frame
// message per frame, and reads each frame's GPU time from the server's reply (timestamps around the FSR 3.1 dispatch).
// The six textures are left as the driver allocated them (no copies in): FSR 3.1's passes run over every pixel
// whatever the content, so this is its cost, not a picture test. Frames go back to back (each waited for).
//
// usage: native_fsr3_bench RENDER_WxH OUTPUT_WxH [FRAMES=600] [SHARPNESS=-1 (off) | 0..1] [COLOR_FORMAT=71]
//   e.g. native_fsr3_bench 2560x1440 3840x2160 600
// Prints one JSON line: mean, median, 95th percentile and max GPU ms over the frames after the first 30.
// BC-250 only (the server picks the 0x13fe GPU); nothing else may be using the GPU for a clean number.
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/native_gpu/nativeFsr3.h"
#include "graphics/native_gpu/upscaler/hlxWire.h"

#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <dlfcn.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

// The FidelityFX backend's global calls, routed to the dispatcher as the emulator's frameGen.cpp does.
extern "C" {
void kyty_ffx_vkGetPhysicalDeviceFeatures(VkPhysicalDevice d, VkPhysicalDeviceFeatures* f) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceFeatures(d, f);
}
void kyty_ffx_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* f) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceFeatures2(d, f);
}
void kyty_ffx_vkGetPhysicalDeviceProperties(VkPhysicalDevice d, VkPhysicalDeviceProperties* p) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties(d, p);
}
void kyty_ffx_vkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2* p) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties2(d, p);
}
void kyty_ffx_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties* p) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties(d, p);
}
VkResult kyty_ffx_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice d, const char* l, uint32_t* n, VkExtensionProperties* p) {
	return VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateDeviceExtensionProperties(d, l, n, p);
}
PFN_vkVoidFunction kyty_ffx_vkGetDeviceProcAddr(VkDevice d, const char* n) {
	return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(d, n);
}
}

namespace {
using namespace NativeUpscaler::Wire;

bool Size(const char* s, uint32_t* w, uint32_t* h) {
	return std::sscanf(s, "%ux%u", w, h) == 2 && *w >= 64 && *h >= 64 && *w <= 8192 && *h <= 8192;
}
uint32_t Bpp(uint32_t f) {
	return f == 1 ? 1 : f == 13 ? 2 : f == 71 ? 8 : 4;
}
WireRegion MakeRegion(uint32_t w, uint32_t h, uint32_t format) {
	const uint32_t bpp   = Bpp(format);
	const uint32_t pitch = ((w * bpp + 255u) & ~255u) / bpp;
	return {0, w, h, pitch, format, bpp, 0};
}

} // namespace

int main(int argc, char** argv) {
	uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
	if (argc < 3 || !Size(argv[1], &rw, &rh) || !Size(argv[2], &ow, &oh) || rw > ow || rh > oh) {
		std::fprintf(stderr, "usage: %s RENDER_WxH OUTPUT_WxH [FRAMES=600] [SHARPNESS=-1|0..1] [COLOR_FORMAT=71]\n", argv[0]);
		return 2;
	}
	const int      frames    = argc > 3 ? std::max(40, std::atoi(argv[3])) : 600;
	const float    sharpness = argc > 4 ? static_cast<float>(std::atof(argv[4])) : -1.0f;
	const uint32_t color_fmt = argc > 5 ? static_cast<uint32_t>(std::atoi(argv[5])) : 71u;

	// The presenter's part: a loader and an instance for the dispatcher (the server makes its own).
	void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	auto  gipa = lib != nullptr ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
	if (gipa == nullptr) {
		std::fprintf(stderr, "no libvulkan.so.1\n");
		return 3;
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(gipa);
	vk::ApplicationInfo    app {.pApplicationName = "native_fsr3_bench", .apiVersion = VK_API_VERSION_1_3};
	vk::InstanceCreateInfo ici {.pApplicationInfo = &app};
	vk::Instance           instance;
	if (vk::createInstance(&ici, nullptr, &instance) != vk::Result::eSuccess) {
		std::fprintf(stderr, "vkCreateInstance failed\n");
		return 3;
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);

	const int s = NativeUpscaler::Fsr3::Start([](const char* line) { std::fprintf(stderr, "%s\n", line); });
	if (s < 0) return 4;
	WireLayout l {};
	l.magic = kLayoutMagic;
	l.count = kRegions;
	l.flags = 0x1u | 0x8u | 0x10u | 0x40u; // Kyty's default: HDR, inverted and infinite depth, dynamic resolution
	l.r[kColor]       = MakeRegion(rw, rh, color_fmt);
	l.r[kDepth]       = MakeRegion(rw, rh, 22);
	l.r[kMotion]      = MakeRegion(rw, rh, 29);
	l.r[kReactive]    = MakeRegion(rw, rh, 1);
	l.r[kComposition] = MakeRegion(rw, rh, 1);
	l.r[kOutput]      = MakeRegion(ow, oh, color_fmt);
	if (send(s, &l, sizeof(l), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(l))) return 5;
	WireLayoutReply rep {};
	char            ctl[CMSG_SPACE(sizeof(int) * kRegions)] {};
	iovec           io {&rep, sizeof(rep)};
	msghdr          m {};
	m.msg_iov        = &io;
	m.msg_iovlen     = 1;
	m.msg_control    = ctl;
	m.msg_controllen = sizeof(ctl);
	if (recvmsg(s, &m, MSG_CMSG_CLOEXEC) != static_cast<ssize_t>(sizeof(rep)) || rep.status != 0) {
		std::fprintf(stderr, "layout refused\n");
		return 5;
	}
	if (auto* c = CMSG_FIRSTHDR(&m); c != nullptr && c->cmsg_type == SCM_RIGHTS) {
		int fds[kRegions];
		std::memcpy(fds, CMSG_DATA(c), sizeof(fds));
		for (int fd: fds) close(fd);
	}

	const int32_t      phases = ffxFsr3UpscalerGetJitterPhaseCount(static_cast<int32_t>(rw), static_cast<int32_t>(ow));
	std::vector<float> gpu;
	double             cpu_sum = 0;
	for (int i = 0; i < frames; i++) {
		WireFrame f {};
		f.magic = kFrameMagic;
		f.id    = static_cast<uint64_t>(i) + 1;
		f.rw = rw, f.rh = rh, f.ow = ow, f.oh = oh;
		ffxFsr3UpscalerGetJitterOffset(&f.jitter[0], &f.jitter[1], i % phases, phases);
		f.mv_scale[0]  = static_cast<float>(rw);
		f.mv_scale[1]  = static_cast<float>(rh);
		f.pre_exposure = 1.0f;
		f.frame_ms     = 16.6667f;
		f.reset        = i == 0 ? 1u : 0u;
		f.backend      = kBackendFsr3;
		f.camera_near  = 0.1f;
		f.camera_far   = 10000.0f;
		f.fov_y        = 1.0f;
		f.meters_per_unit = 1.0f;
		f.sharpen      = sharpness >= 0 ? 1u : 0u;
		f.sharpness    = sharpness >= 0 ? sharpness : 0.0f;
		WireDone d {};
		if (send(s, &f, sizeof(f), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(f)) ||
		    recv(s, &d, sizeof(d), 0) != static_cast<ssize_t>(sizeof(d)) || d.magic != kDoneMagic || d.status != 0 || d.id != f.id) {
			std::fprintf(stderr, "frame %d failed (status %d)\n", i, d.status);
			return 6;
		}
		if (i >= 30) { // (the first ones: context warm-up, clocks ramping)
			gpu.push_back(d.gpu_ms_hlx);
			cpu_sum += d.cpu_ms;
		}
	}
	close(s);
	NativeUpscaler::Fsr3::Join(5.0);
	std::sort(gpu.begin(), gpu.end());
	double sum = 0;
	for (float v: gpu) sum += v;
	std::printf("{\"render\":[%u,%u],\"output\":[%u,%u],\"color_format\":%u,\"sharpness\":%g,\"frames\":%zu,\"gpu_ms_mean\":%.3f,"
	            "\"gpu_ms_p50\":%.3f,\"gpu_ms_p95\":%.3f,\"gpu_ms_max\":%.3f,\"cpu_ms_mean\":%.3f}\n",
	            rw, rh, ow, oh, color_fmt, static_cast<double>(sharpness), gpu.size(), sum / static_cast<double>(gpu.size()),
	            static_cast<double>(gpu[gpu.size() / 2]), static_cast<double>(gpu[gpu.size() * 95 / 100]),
	            static_cast<double>(gpu.back()), cpu_sum / static_cast<double>(gpu.size()));
	instance.destroy();
	return 0;
}
