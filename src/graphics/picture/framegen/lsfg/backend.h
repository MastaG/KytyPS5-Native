// libkyty-lsfg.so (tools/kyty-lsfg, GPL-3.0-or-later): MAKO Renderer's frame generation backend, of the lsfg-vk line, which runs Lossless Scaling's model
// (LSFG 3) from the user's own Lossless.dll, behind a small C interface. Kyty ships neither and links neither: it loads the library when LSFG is chosen. The
// model runs on Kyty's own device and in its queue, on images and a timeline that both open.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/lsfg/settings.h"

#include <array>
#include <cstdint>
#include <string>

namespace Picture::FrameGen::Lsfg {

// Kyty's device, for the library (KLsfgHost in its shared_device.h).
struct Host {
	VkInstance                instance               = VK_NULL_HANDLE;
	VkPhysicalDevice          physical_device        = VK_NULL_HANDLE;
	VkDevice                  device                 = VK_NULL_HANDLE;
	VkQueue                   queue                  = VK_NULL_HANDLE;
	uint32_t                  queue_family           = 0;
	PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;
	void (*lock)(void* user)                         = nullptr; // the queue's mutex
	void (*unlock)(void* user)                       = nullptr;
	void* user                                       = nullptr;
	// What the device was made with.
	int shader_float16 = 0, robust_image_access2 = 0, storage_image_extended_formats = 0;

	static Host Of(Libs::Graphics::GraphicContext& graphics);
};

// The library's functions (kyty_lsfg.cpp says what each does). Those with `err` write there why they answered 0 or null.
struct Api {
	static constexpr int kVersion = 3;

	int (*abi_version)()                                          = nullptr;
	void* (*create)(const Host* host, const char* dll, int half, char* err, int len) = nullptr;
	int (*packed_hdr10)(void*)                                    = nullptr;
	int (*open)(void*, int source0, int source1, int output, int timeline, uint32_t width, uint32_t height, int encoding, float flow, int performance, int profile,
	            float* applied_flow, char* err, int len)                    = nullptr;
	int (*schedule)(void*, int64_t interval_ns, char* err, int len)        = nullptr;
	int (*history)(void*, int64_t interval_ns, char* err, int len)         = nullptr;
	int (*profile)(void*, double* span_us, double* prepass_us)             = nullptr;
	void (*close)(void*)                                                   = nullptr;
	void (*destroy)(void*)                                                 = nullptr;

	// Loaded once and never unloaded. Null: `why`.
	static const Api* Load(const std::string& path, std::string* why);
};

// The model, and one context of it for frames of one size and encoding. One thread at a time.
class Backend {
public:
	Backend() = default;
	~Backend() { Destroy(); }
	Backend(const Backend&)            = delete;
	Backend& operator=(const Backend&) = delete;

	// Each empty: done; else why not. Start reads the DLL.
	std::string        Start(const Api& api, const Host& host, const Settings& settings);
	[[nodiscard]] bool TakesHdr10() const { return m_api->packed_hdr10(m_model) != 0; } // PQ in A2B10G10R10
	struct Shared { // opaque fds; the backend's from Open on, whatever comes of it
		std::array<int, 2> sources {-1, -1};
		int                output = -1, timeline = -1;
	};
	std::string Open(const Shared& shared, uint32_t width, uint32_t height, bool hdr10, const Settings& settings);

	[[nodiscard]] bool  IsOpen() const { return m_open; }
	[[nodiscard]] float Flow() const { return m_flow; } // as it runs: the backend has its own bounds
	// The last source is there once the timeline has its value. The frame halfway between it and the one before into the output, and the timeline one further;
	// `prime`: neither, that source begins a history. It waits for the GPU's work for the last call.
	std::string Schedule(bool prime, double interval);
	// The GPU's time for the last frame, which is done, in ms; 0: not known.
	[[nodiscard]] double LastMs() const;

	void Close(); // the GPU's work on Kyty's side is done with what was shared
	void Destroy();

private:
	const Api* m_api   = nullptr;
	void*      m_model = nullptr;
	bool       m_open  = false;
	float      m_flow  = 0;
};

} // namespace Picture::FrameGen::Lsfg
