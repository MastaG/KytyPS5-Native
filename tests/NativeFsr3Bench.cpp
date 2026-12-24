// native_fsr3_bench: GPU time of the in-process FSR 3.1 upscaler (graphics/picture/upscale/fsr31) on synthetic
// frames, without a game. It plays Kyty's part of the wire protocol (picture/upscale/wire.h): the layout, then one frame
// message per frame, and reads each frame's GPU time from the server's reply (timestamps around the FSR 3.1 dispatch).
// The six textures are left as the driver allocated them (no copies in): FSR 3.1's passes run over every pixel
// whatever the content, so this is its cost, not a picture test. Frames go back to back (each waited for).
//
// usage: native_fsr3_bench RENDER_WxH OUTPUT_WxH [FRAMES=600] [SHARPNESS=-1 (off) | 0..1] [COLOR_FORMAT=71]
//   e.g. native_fsr3_bench 2560x1440 3840x2160 600
// Prints one JSON line: mean, median, 95th percentile and max GPU ms over the frames after the first 30.
// BC-250 only (the server picks the 0x13fe GPU); nothing else may be using the GPU for a clean number.
//
// Memory (upscaler memory diet): every run also prints one {"mem":...} line to stderr per stage (start, server,
// layout = six images exported, frame1 = context created, frames, closed): MemAvailable, this process's RSS and DRM
// buffer totals (fdinfo), and the same summed over the HLX helper's processes (comm hlx_server*, wineserver, *.exe).
// BENCH_HLX_SOCKET=<path>: talk to an HLX helper already listening there (started as Kyty starts it) instead of the
// in-process FSR 3.1 server; BENCH_BACKEND=0 (HLX FSR 4, default with a socket) | 1 (HLX DLSS) | 2 (FSR 3.1).
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fsr31Settings.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/wire.h"

#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <set>
#include <string>
#include <thread>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

// The FidelityFX backend's global calls, routed to the dispatcher as the emulator's ffxVulkanCalls.cpp does.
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
using namespace Picture::Upscale::Wire;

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

// ---- memory snapshots (MiB) ----
long MeminfoMiB(const char* key) {
	FILE* f = std::fopen("/proc/meminfo", "r");
	if (f == nullptr) return -1;
	char line[256];
	long v = -1;
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		if (std::strncmp(line, key, std::strlen(key)) == 0) {
			v = std::atol(line + std::strlen(key)) / 1024;
			break;
		}
	}
	std::fclose(f);
	return v;
}
struct ProcMem {
	long rss = 0, anon = 0, gtt = 0, vram = 0; // MiB; gtt/vram: DRM fdinfo drm-total-* (or drm-memory-*), per client once
	int  procs = 0;
};
void AddProc(const std::string& pid, ProcMem* m, std::set<std::string>* clients) {
	if (FILE* f = std::fopen(("/proc/" + pid + "/status").c_str(), "r")) {
		char line[256];
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			if (std::strncmp(line, "VmRSS:", 6) == 0) m->rss += std::atol(line + 6) / 1024;
			if (std::strncmp(line, "RssAnon:", 8) == 0) m->anon += std::atol(line + 8) / 1024;
		}
		std::fclose(f);
	}
	m->procs++;
	DIR* d = opendir(("/proc/" + pid + "/fdinfo").c_str());
	if (d == nullptr) return;
	while (dirent* e = readdir(d)) {
		if (e->d_name[0] == '.') continue;
		FILE* f = std::fopen(("/proc/" + pid + "/fdinfo/" + e->d_name).c_str(), "r");
		if (f == nullptr) continue;
		char        line[256];
		std::string client;
		long        gtt = -1, vram = -1, mgtt = -1, mvram = -1;
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			auto val = [&](const char* k) { return std::strncmp(line, k, std::strlen(k)) == 0 ? std::atol(line + std::strlen(k)) : -1L; };
			if (std::strncmp(line, "drm-client-id:", 14) == 0) client = std::to_string(std::atol(line + 14));
			if (long v = val("drm-total-gtt:"); v >= 0) gtt = v;
			if (long v = val("drm-total-vram:"); v >= 0) vram = v;
			if (long v = val("drm-memory-gtt:"); v >= 0) mgtt = v;
			if (long v = val("drm-memory-vram:"); v >= 0) mvram = v;
		}
		std::fclose(f);
		if (client.empty() || !clients->insert(client).second) continue; // (one DRM client, several fds)
		m->gtt += (gtt >= 0 ? gtt : std::max(0L, mgtt)) / 1024;          // KiB
		m->vram += (vram >= 0 ? vram : std::max(0L, mvram)) / 1024;
	}
	closedir(d);
}
bool HelperComm(const std::string& pid) {
	FILE* f = std::fopen(("/proc/" + pid + "/comm").c_str(), "r");
	if (f == nullptr) return false;
	char c[64] {};
	const bool ok = std::fgets(c, sizeof(c), f) != nullptr;
	std::fclose(f);
	if (!ok) return false;
	std::string s(c);
	while (!s.empty() && (s.back() == '\n')) s.pop_back();
	return s.rfind("hlx_server", 0) == 0 || s == "wineserver" || (s.size() > 4 && s.compare(s.size() - 4, 4, ".exe") == 0);
}
void Mem(const char* stage) {
	ProcMem               self, helper;
	std::set<std::string> c1, c2;
	AddProc(std::to_string(getpid()), &self, &c1);
	if (DIR* d = opendir("/proc")) {
		while (dirent* e = readdir(d)) {
			if (e->d_name[0] < '0' || e->d_name[0] > '9' || std::atoi(e->d_name) == getpid()) continue;
			if (HelperComm(e->d_name)) AddProc(e->d_name, &helper, &c2);
		}
		closedir(d);
	}
	std::fprintf(stderr,
	             "{\"mem\":\"%s\",\"available_mib\":%ld,\"self\":{\"rss\":%ld,\"anon\":%ld,\"gtt\":%ld,\"vram\":%ld},"
	             "\"helper\":{\"procs\":%d,\"rss\":%ld,\"anon\":%ld,\"gtt\":%ld,\"vram\":%ld}}\n",
	             stage, MeminfoMiB("MemAvailable:"), self.rss, self.anon, self.gtt, self.vram, helper.procs, helper.rss, helper.anon,
	             helper.gtt, helper.vram);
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
	const char*    hlx_sock  = std::getenv("BENCH_HLX_SOCKET");
	const uint32_t backend   = std::getenv("BENCH_BACKEND") != nullptr ? static_cast<uint32_t>(std::atoi(std::getenv("BENCH_BACKEND")))
	                           : hlx_sock != nullptr                   ? kBackendHlxFsr4
	                                                                   : kBackendFsr3;
	Mem("start");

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

	static auto& server = *new Picture::Upscale::Fsr31::Host(Picture::Upscale::Fsr31::Serve, Picture::Control::ReadFsr31Settings());
	Picture::LogSetSink([](const char* line) { std::fprintf(stderr, "%s\n", line); });
	int s = -1;
	if (hlx_sock != nullptr) { // an HLX helper already listening (it may still be loading: Wine, vkd3d)
		s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		sockaddr_un addr {};
		addr.sun_family = AF_UNIX;
		std::strncpy(addr.sun_path, hlx_sock, sizeof(addr.sun_path) - 1);
		bool ok = false;
		for (int i = 0; i < 600 && !ok; i++) {
			ok = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
			if (!ok) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		if (!ok) {
			std::fprintf(stderr, "no HLX helper at %s\n", hlx_sock);
			return 4;
		}
	} else {
		s = server.Start();
	}
	if (s < 0) return 4;
	Mem("server");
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
	Mem("layout");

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
		f.backend      = backend;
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
		if (i == 0) Mem("frame1"); // (the context is created by the first frame)
		if (i >= 30) { // (the first ones: context warm-up, clocks ramping)
			gpu.push_back(d.gpu_ms_hlx);
			cpu_sum += d.cpu_ms;
		}
	}
	Mem("frames");
	close(s);
	if (hlx_sock == nullptr) {
		server.Join(5.0);
	} else {
		std::this_thread::sleep_for(std::chrono::seconds(3)); // (the helper exits once its socket closes)
	}
	Mem("closed");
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
