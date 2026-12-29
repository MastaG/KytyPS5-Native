// SPDX-License-Identifier: MIT
// The helper's other mode: hlx_server.exe.so --framegen <nvngx_dlssg.dll, a Windows path>, with KYTY_HLX_FG_SOCKET. HelixSR's frame generation for Kyty.
//
// Loads HelixSR's library UNMODIFIED through the public frame generation interface of NVIDIA's NGX, whose parameters the caller supplies. It owns the shared images
// as D3D12 textures and hands them to Kyty as descriptors, as the upscalers' mode does; Kyty's GPU work writes and reads them, and no copy is made here. The
// messages: src/graphics/picture/framegen/helix/wire.h. A process of its own: it works while an upscaler does, and either can be off.
//
// (The motion's scale is in pixels of its plane: NVIDIA's header says otherwise, and HelixSR then mixes the two frames. Measured 2026-12-29.)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "graphics/picture/framegen/helix/wire.h"
#include "wine_vk_export.h" // WineVk

namespace Wire = Picture::FrameGen::Helix::Wire;
#define MSABI __attribute__((ms_abi))

namespace { // (hlx_server.cpp has a Frame and a Layout of its own)

static double Now() {
	timespec t {};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}
static void Check(HRESULT h, const char* what) {
	if (SUCCEEDED(h)) return;
	printf("HLX_FG FAIL %s hr=%08lx\n", what, (unsigned long)h);
	_exit(2);
}

// ---- The parameters: an object with the table of functions that MSVC gives NVSDK_NGX_Parameter (overloads in reverse order) ----
struct Params {
	struct Value {
		int       type = 0; // 1 integer, 2 floating point, 3 pointer
		long long i    = 0;
		double    d    = 0;
		void*     p    = nullptr;
	};
	void* const*                 table;
	std::map<std::string, Value> values;

	void I(const std::string& n, long long v) { values[n] = {1, v, double(v), nullptr}; }
	void F(const std::string& n, double v) { values[n] = {2, (long long)v, v, nullptr}; }
	void P(const std::string& n, void* v) { values[n] = {3, 0, 0, v}; }
};
constexpr int kOk = 1, kAbsent = int(0xBAD00000);
static Params* Of(const void* s) {
	return const_cast<Params*>(static_cast<const Params*>(s));
}
template <class T>
static MSABI int GetNumber(const void* s, const char* n, T* out) {
	const auto it = Of(s)->values.find(n);
	if (it == Of(s)->values.end() || out == nullptr) return kAbsent;
	const auto& v = it->second;
	*out          = v.type == 2 ? T(v.d) : v.type == 1 ? T(v.i) : T(reinterpret_cast<uintptr_t>(v.p));
	return kOk;
}
static MSABI int GetPointer(const void* s, const char* n, void** out) {
	const auto it = Of(s)->values.find(n);
	if (it == Of(s)->values.end() || out == nullptr || it->second.type != 3) return kAbsent;
	*out = it->second.p;
	return kOk;
}
template <class T>
static MSABI void SetInteger(void* s, const char* n, T v) {
	Of(s)->I(n, (long long)v);
}
template <class T>
static MSABI void SetFloating(void* s, const char* n, T v) {
	Of(s)->F(n, v);
}
static MSABI void SetPointer(void* s, const char* n, void* v) {
	Of(s)->P(n, v);
}
static MSABI void Clear(void* s) {
	Of(s)->values.clear();
}
static void* const kTable[17] = {(void*)SetPointer, (void*)SetPointer, (void*)SetPointer, (void*)&SetInteger<int>, (void*)&SetInteger<unsigned>, (void*)&SetFloating<double>,
                                 (void*)&SetFloating<float>, (void*)&SetInteger<unsigned long long>, (void*)GetPointer, (void*)GetPointer, (void*)GetPointer,
                                 (void*)&GetNumber<int>, (void*)&GetNumber<unsigned>, (void*)&GetNumber<double>, (void*)&GetNumber<float>, (void*)&GetNumber<unsigned long long>, (void*)Clear};

// ---- D3D12 ----
struct Gpu {
	ID3D12Device*              device {};
	ID3D12CommandQueue*        queue {};
	ID3D12CommandAllocator*    allocator {};
	ID3D12GraphicsCommandList* list {};
	ID3D12Fence*               fence {};
	ID3D12QueryHeap*           queries {};
	ID3D12Resource*            times {};
	HANDLE                     event {};
	UINT64                     value = 0, frequency = 1;

	bool Make() {
		IDXGIFactory4* factory {};
		Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "factory");
		IDXGIAdapter1* adapter {};
		for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++) {
			DXGI_ADAPTER_DESC1 d {};
			adapter->GetDesc1(&d);
			if (d.VendorId == 0x1002 && d.DeviceId == 0x13fe) break;
			adapter->Release();
			adapter = nullptr;
		}
		if (!adapter) return false;
		Check(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "device");
		D3D12_COMMAND_QUEUE_DESC q {};
		// A compute queue: its work runs beside the title's, whose frame holds the one graphics ring for 20 ms and more. KYTY_HLX_FG_QUEUE=direct: on that ring.
		const char* ring = getenv("KYTY_HLX_FG_QUEUE");
		q.Type           = ring != nullptr && strcmp(ring, "direct") == 0 ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
		printf("HLX_FG queue %s\n", q.Type == D3D12_COMMAND_LIST_TYPE_DIRECT ? "direct" : "compute");
		Check(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "queue");
		Check(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)), "allocator");
		Check(device->CreateCommandList(0, q.Type, allocator, nullptr, IID_PPV_ARGS(&list)), "list");
		list->Close();
		Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
		event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
		queue->GetTimestampFrequency(&frequency);
		D3D12_QUERY_HEAP_DESC h {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
		Check(device->CreateQueryHeap(&h, IID_PPV_ARGS(&queries)), "queries");
		D3D12_HEAP_PROPERTIES back {};
		back.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC b {};
		b.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
		b.Width            = 64;
		b.Height           = 1;
		b.DepthOrArraySize = 1;
		b.MipLevels        = 1;
		b.SampleDesc.Count = 1;
		b.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		Check(device->CreateCommittedResource(&back, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&times)), "times");
		return true;
	}
	void Begin() {
		allocator->Reset();
		list->Reset(allocator, nullptr);
		list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
	}
	bool Run(float* ms) { // and waits, 500 ms at most
		list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
		list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, times, 0);
		Check(list->Close(), "close");
		ID3D12CommandList* lists[] = {list};
		queue->ExecuteCommandLists(1, lists);
		queue->Signal(fence, ++value);
		fence->SetEventOnCompletion(value, event);
		if (WaitForSingleObject(event, 500) != WAIT_OBJECT_0 || device->GetDeviceRemovedReason() != S_OK) return false;
		uint64_t* t {};
		if (ms != nullptr && SUCCEEDED(times->Map(0, nullptr, (void**)&t))) {
			*ms = float((t[1] - t[0]) * 1e3 / frequency);
			times->Unmap(0, nullptr);
		}
		return true;
	}
};

// ---- The library ----
struct Library {
	using InitFn     = int(MSABI*)(unsigned long long, const uint16_t*, ID3D12Device*, int, const void*);
	using PopulateFn = int(MSABI*)(void*);
	using CreateFn   = int(MSABI*)(ID3D12GraphicsCommandList*, int, void*, void**);
	using EvaluateFn = int(MSABI*)(ID3D12GraphicsCommandList*, const void*, void*, void*);
	static constexpr int kFrameGeneration = 11, kApi = 0x15;

	Params     params {kTable, {}};
	EvaluateFn evaluate {};
	void*      feature {};
	float      projection[16] {}, inverse[16] {}, one[16] {};

	std::string Open(const char* path, Gpu& gpu, const Wire::Open& o) {
		HMODULE dll = LoadLibraryA(path);
		if (!dll) return "the library could not be loaded";
		const auto init     = (InitFn)GetProcAddress(dll, "NVSDK_NGX_D3D12_Init_Ext");
		const auto populate = (PopulateFn)GetProcAddress(dll, "NVSDK_NGX_D3D12_PopulateParameters_Impl");
		const auto create   = (CreateFn)GetProcAddress(dll, "NVSDK_NGX_D3D12_CreateFeature");
		evaluate            = (EvaluateFn)GetProcAddress(dll, "NVSDK_NGX_D3D12_EvaluateFeature");
		if (!init || !create || !evaluate) return "the library has other functions";
		static const uint16_t data[] = {'C', ':', '\\', 0};
		static const void*    info[16] {};
		if (init(0x4b595459ull /* "KYTY" */, data, gpu.device, kApi, info) != kOk) return "the library does not start";
		if (populate) populate(&params);
		auto& p = params;
		for (const char* n: {"Width", "DLSSG.Width"}) p.I(n, o.w);
		for (const char* n: {"Height", "DLSSG.Height"}) p.I(n, o.h);
		p.I("CreationNodeMask", 1);
		p.I("VisibilityNodeMask", 1);
		p.I("DLSSG.BackbufferFormat", o.ten_bit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
		p.I("DLSSG.InternalWidth", o.gw);
		p.I("DLSSG.InternalHeight", o.gh);
		p.I("DLSSG.DynamicResolution", 1);
		p.I("DLSSG.MultiFrameCount", 5); // the most that is asked for
		gpu.Begin();
		const int made = create(gpu.list, kFrameGeneration, &params, &feature);
		if (!gpu.Run(nullptr) || made != kOk) return "the library makes no frame generation";
		for (int i = 0; i < 4; i++) one[i * 5] = 1;
		p.P("DLSSG.CameraViewToClip", projection);
		p.P("DLSSG.ClipToCameraView", inverse);
		for (const char* n: {"DLSSG.ClipToLensClip", "DLSSG.ClipToPrevClip", "DLSSG.PrevClipToClip"}) p.P(n, one);
		p.I("DLSSG.ColorBuffersHDR", o.hdr);
		p.I("DLSSG.DepthInverted", o.depth_inverted);
		p.I("DLSSG.CameraMotionIncluded", 1);
		p.I("DLSSG.EnableInterp", 1);
		p.I("DLSSG.MultiFrameIndex", 1);
		for (const char* n: {"DLSSG.NotRenderingGameFrames", "DLSSG.OrthoProjection", "DLSSG.MvecDilated", "DLSSG.MvecJittered", "DLSSG.EvalFlags", "DLSSG.MenuDetectionEnabled"}) p.I(n, 0);
		for (const char* n: {"Backbuffer", "InputBackbuffer", "HUDLess", "OutputInterpolated"}) {
			p.I(std::string("DLSSG.") + n + "SubrectWidth", o.w);
			p.I(std::string("DLSSG.") + n + "SubrectHeight", o.h);
		}
		p.F("DLSSG.CameraAspectRatio", double(o.w) / o.h);
		p.F("DLSSG.CameraUpY", 1);
		p.F("DLSSG.CameraRightX", 1);
		p.F("DLSSG.CameraFwdZ", 1);
		for (const char* n: {"UpX", "UpZ", "RightY", "RightZ", "FwdX", "FwdY", "PosX", "PosY", "PosZ"}) p.F(std::string("DLSSG.Camera") + n, 0);
		return {};
	}

	bool Record(ID3D12GraphicsCommandList* list, ID3D12Resource* const* images, const Wire::Open& o, const Wire::Frame& f, uint32_t count, uint32_t index) {
		auto&        p     = params;
		const bool   fov   = std::isfinite(f.fov_y) && f.fov_y > 0.01f && f.fov_y < 3.1f;
		const float  angle = fov ? f.fov_y : 1.0f, y = 1 / std::tan(angle / 2), x = y * o.h / o.w;
		// FidelityFX's planes: with an inverted depth `near_plane` is the far one, and may be infinite.
		const float  a = std::min(f.near_plane, f.far_plane), nearest = std::isfinite(a) && a > 0 ? a : 0.1f;
		projection[0]  = x, projection[5] = y, projection[11] = 1, projection[14] = nearest;
		inverse[0]     = 1 / x, inverse[5] = 1 / y, inverse[14] = 1, inverse[11] = 1 / nearest;
		p.F("DLSSG.CameraNear", nearest);
		p.F("DLSSG.CameraFar", std::max(f.near_plane, f.far_plane));
		p.F("DLSSG.CameraFOV", angle);
		p.F("DLSSG.JitterOffsetX", f.jitter[0]);
		p.F("DLSSG.JitterOffsetY", f.jitter[1]);
		p.F("DLSSG.MvecScaleX", f.mv_scale[0]);
		p.F("DLSSG.MvecScaleY", f.mv_scale[1]);
		for (const char* n: {"DLSSG.MVecsSubrectWidth", "DLSSG.DepthSubrectWidth"}) p.I(n, f.gw);
		for (const char* n: {"DLSSG.MVecsSubrectHeight", "DLSSG.DepthSubrectHeight"}) p.I(n, f.gh);
		p.I("DLSSG.MultiFrameCount", count);
		p.I("DLSSG.MultiFrameIndex", index);
		p.I("DLSSG.Reset", f.reset);
		p.I("DLSSG.BackbufferFrameID", (long long)f.id);
		p.P("DLSSG.Backbuffer", images[f.no_hud && f.own_hud ? Wire::kNoHud : Wire::kReal]);
		p.P("DLSSG.HUDLess", images[f.no_hud ? Wire::kNoHud : Wire::kReal]);
		p.P("DLSSG.Depth", images[Wire::kDepth]);
		p.P("DLSSG.MVecs", images[Wire::kMotion]);
		p.P("DLSSG.OutputInterpolated", images[Wire::kOutput]);
		return evaluate(list, feature, &params, nullptr) == kOk;
	}
};

// The size its pictures are made at is not among the parameters: the library's log, next to it, has it with every picture it writes of.
static std::string LogOf(const char* library_path) {
	std::string at = library_path;
	if (at.size() < 3 || at[1] != ':') return {};
	at = at.substr(2, at.find_last_of("\\/") - 1) + "helixsr_fg.log"; // (Z: is the root)
	std::replace(at.begin(), at.end(), '\\', '/');
	return at;
}
static void MadeAt(const std::string& log, uint32_t* w, uint32_t* h) {
	FILE* f = fopen(log.c_str(), "rb");
	if (f == nullptr) return;
	static char text[32768 + 1];
	fseek(f, 0, SEEK_END);
	fseek(f, std::max(0L, ftell(f) - 32768), SEEK_SET);
	text[fread(text, 1, 32768, f)] = 0;
	fclose(f);
	uint32_t now[2];
	for (const char* q = text; (q = strstr(q, "HelixSR FG frame ")) != nullptr; q++) { // (the last one; there are others with these words)
		if (sscanf(q, "HelixSR FG frame %*u: colour %ux%u", &now[0], &now[1]) == 2) *w = now[0], *h = now[1];
	}
}

// ---- Kyty ----
static int Listen(const char* path) {
	const int   listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	strncpy(at.sun_path, path, sizeof(at.sun_path) - 1);
	unlink(path);
	if (bind(listener, (sockaddr*)&at, sizeof(at)) || listen(listener, 1)) return -1;
	printf("HLX_FG listening %s\n", path);
	int s;
	do {
		s = accept(listener, nullptr, nullptr);
	} while (s < 0 && errno == EINTR);
	close(listener);
	unlink(path);
	return s;
}
static bool Receive(int s, void* to, size_t bytes) {
	ssize_t got;
	do {
		got = recv(s, to, bytes, 0); // (Wine's thread signals interrupt it)
	} while (got < 0 && errno == EINTR);
	return got == ssize_t(bytes);
}
static bool Send(int s, const void* from, size_t bytes, const int* fds) {
	iovec  io {const_cast<void*>(from), bytes};
	char   control[CMSG_SPACE(sizeof(int) * Wire::kImages)] {};
	msghdr m {};
	m.msg_iov    = &io;
	m.msg_iovlen = 1;
	if (fds != nullptr) {
		m.msg_control    = control;
		m.msg_controllen = sizeof(control);
		auto* c          = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(int) * Wire::kImages);
		memcpy(CMSG_DATA(c), fds, sizeof(int) * Wire::kImages);
	}
	ssize_t sent;
	do {
		sent = sendmsg(s, &m, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	return sent == ssize_t(bytes);
}

static std::string MakeImages(Gpu& gpu, const Wire::Open& o, ID3D12Resource** images, int* fds, uint64_t* bytes) {
	static WineVk vk;
	if (!vk.Init()) return "no Vulkan device to share with";
	D3D12_HEAP_PROPERTIES own {};
	own.Type = D3D12_HEAP_TYPE_DEFAULT;
	for (uint32_t i = 0; i < Wire::kImages; i++) {
		const bool          plane = i == Wire::kDepth || i == Wire::kMotion;
		D3D12_RESOURCE_DESC d {};
		d.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		d.Width            = plane ? o.gw : o.w;
		d.Height           = plane ? o.gh : o.h;
		d.DepthOrArraySize = 1;
		d.MipLevels        = 1;
		d.SampleDesc.Count = 1;
		d.Format           = i == Wire::kDepth ? DXGI_FORMAT_R32_FLOAT : i == Wire::kMotion ? DXGI_FORMAT_R16G16_FLOAT : o.ten_bit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
		d.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
		const VkFormat f   = i == Wire::kDepth ? VK_FORMAT_R32_SFLOAT : i == Wire::kMotion ? VK_FORMAT_R16G16_SFLOAT : o.ten_bit ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM;
		if (FAILED(gpu.device->CreateCommittedResource(&own, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&images[i])))) return "no memory for the shared images";
		HANDLE h {};
		if (FAILED(gpu.device->CreateSharedHandle(images[i], nullptr, GENERIC_ALL, nullptr, &h))) return "an image could not be shared";
		fds[i] = vk.ImportAndExport(h, f, UINT(d.Width), d.Height, &bytes[i]);
		if (fds[i] < 0) return "an image has no descriptor";
	}
	return {};
}

} // namespace

int HlxFrameGen(const char* library_path) {
	const char* path = getenv("KYTY_HLX_FG_SOCKET");
	if (!path) return printf("HLX_FG FAIL no KYTY_HLX_FG_SOCKET\n"), 1;
	if (const char* other = OtherWine()) return printf("HLX_FG FAIL Wine %s, needs 11.0\n", other), 10;
	const int s = Listen(path);
	if (s < 0) return 4;
	Wire::Open o {};
	if (!Receive(s, &o, sizeof(o)) || o.magic != Wire::kOpenMagic) return printf("HLX_FG FAIL open\n"), 5;
	printf("HLX_FG open %ux%u hdr=%u ten_bit=%u planes %ux%u inverted=%u\n", o.w, o.h, o.hdr, o.ten_bit, o.gw, o.gh, o.depth_inverted);

	static Gpu      gpu;
	static Library  library;
	ID3D12Resource* images[Wire::kImages] {};
	int             fds[Wire::kImages] = {-1, -1, -1, -1, -1};
	Wire::Opened    opened {Wire::kOpenMagic, 0, {}, {}};
	std::string     why = gpu.Make() ? "" : "no BC-250";
	if (why.empty()) why = MakeImages(gpu, o, images, fds, opened.bytes);
	const std::string log = LogOf(library_path);
	unlink(log.c_str()); // (what an earlier process wrote is no answer)
	if (why.empty()) why = library.Open(library_path, gpu, o);
	opened.status = why.empty() ? 0 : -1;
	snprintf(opened.why, sizeof(opened.why), "%s", why.c_str());
	printf("HLX_FG opened status=%d %s\n", opened.status, opened.why);
	if (!Send(s, &opened, sizeof(opened), why.empty() ? fds : nullptr) || !why.empty()) return 7;
	for (const int fd: fds) close(fd);

	uint32_t    size[2] {};
	bool        sized = false;
	Wire::Frame f {};
	for (uint64_t n = 0; Receive(s, &f, sizeof(f)) && f.magic == Wire::kFrameMagic; n++) {
		const double t0 = Now();
		Wire::Done   done {Wire::kDoneMagic, 0, f.id, 0, 0, 0, 0};
		const auto   make = [&](uint32_t count, uint32_t index) {
			float ms = 0;
			gpu.Begin();
			const bool recorded = library.Record(gpu.list, images, o, f, count, index);
			const bool ran      = gpu.Run(&ms);
			done.gpu_ms += ms;
			return recorded && ran;
		};
		// The library takes a real frame in only with its first picture (wire.h).
		bool ok = f.first == 0 || f.index == 1 || make(std::max(f.count, 1u), 1);
		if (ok && f.count != 0) ok = make(f.count, f.index);
		done.status = ok ? 0 : -1;
		done.cpu_ms = float(Now() - t0);
		if (!sized && n % 30 == 2 && n < Wire::kLooksForSize) MadeAt(log, &size[0], &size[1]);
		if (!sized && size[0] != 0) printf("HLX_FG pictures made at %ux%u\n", size[0], size[1]);
		sized       = size[0] != 0;
		done.made_w = size[0], done.made_h = size[1];
		if (n < 4 || n % 600 == 0 || done.status != 0)
			printf("HLX_FG frame %llu reset=%u no_hud=%u own_hud=%u first=%u picture %u of %u planes %ux%u status=%d gpu=%.3f cpu=%.3f ms\n", (unsigned long long)f.id, f.reset, f.no_hud, f.own_hud, f.first, f.index, f.count, f.gw, f.gh, done.status, done.gpu_ms, done.cpu_ms);
		if (!Send(s, &done, sizeof(done), nullptr) || done.status != 0) break;
	}
	printf("HLX_FG exit\n");
	_exit(0);
}
