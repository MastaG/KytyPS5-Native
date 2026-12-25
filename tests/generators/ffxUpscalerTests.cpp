// The context of FidelityFX's FSR 3 upscaler, which Kyty's own FSR 3.1 makes on a device of its own (upscale/fsr31/context.cpp), with the real SDK.
#include "generators/fakeVulkan.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "picture/check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>

namespace {
struct Freed {
	void operator()(void* p) const { std::free(p); }
};
// A backend on a device, and the context.
struct Upscaler {
	Libs::Graphics::GraphicContext      graphics;
	VkDeviceContext                     device {};
	std::unique_ptr<void, Freed>        scratch;
	FfxInterface                        backend {};
	alignas(64) FfxFsr3UpscalerContext  context {};

	explicit Upscaler(PFN_vkGetDeviceProcAddr functions = nullptr) {
		FakeVulkan::Prepare(graphics);
		device = {static_cast<VkDevice>(graphics.device), static_cast<VkPhysicalDevice>(graphics.physical_device),
		          functions != nullptr ? functions : VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr};
		const size_t bytes = (ffxGetScratchMemorySizeVK(device.vkPhysicalDevice, FFX_FSR3UPSCALER_CONTEXT_COUNT) + 63u) & ~size_t {63};
		scratch.reset(std::aligned_alloc(64, bytes));
		std::memset(scratch.get(), 0, bytes);
		CHECK(ffxGetInterfaceVK(&backend, ffxGetDeviceVK(&device), scratch.get(), bytes, FFX_FSR3UPSCALER_CONTEXT_COUNT) == FFX_OK);
	}
	bool Make() {
		FfxFsr3UpscalerContextDescription d {};
		d.flags            = 0x59;
		d.maxRenderSize    = {2560, 1440};
		d.maxUpscaleSize   = {3840, 2160};
		d.backendInterface = backend;
		return ffxFsr3UpscalerContextCreate(&context, &d) == FFX_OK;
	}
};
} // namespace

// Whatever call fails while it is made, nothing is left of it: nobody could free it any more.
PICTURE_TEST(FfxUpscalerFailedStart) {
	FakeVulkan::Restart();
	long calls = 0;
	{
		Upscaler u;
		CHECK(u.Make() && FakeVulkan::Living() > 100);
		calls = FakeVulkan::Calls();
		CHECK(ffxFsr3UpscalerContextDestroy(&u.context) == FFX_OK);
	}
	CHECK(calls > 100 && FakeVulkan::Living() == 0);
	for (long at = 1; at <= calls; at++) {
		FakeVulkan::Restart(at);
		Upscaler   u;
		const bool made = u.Make();
		if (made) CHECK(ffxFsr3UpscalerContextDestroy(&u.context) == FFX_OK);
		if (FakeVulkan::Living() != 0) std::fprintf(stderr, "failing call %ld of %ld (made: %d) leaves %s\n", at, calls, made, FakeVulkan::Inventory().c_str());
		CHECK(!made && FakeVulkan::Living() == 0);
	}
}

// The upscaler and frame generation each have a device, and start whenever they like: neither is made on the other's.
PICTURE_TEST(FfxBackendsKeepTheirDevice) {
	static int  g_asked;
	const auto  counts = [](VkDevice device, const char* name) { return g_asked++, VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(device, name); };
	FakeVulkan::Restart();
	Upscaler mine(counts);
	Upscaler other; // (before the first one has made its context)
	g_asked = 0;
	CHECK(other.Make() && g_asked == 0);
	CHECK(mine.Make() && g_asked > 0);
	CHECK(ffxFsr3UpscalerContextDestroy(&mine.context) == FFX_OK && ffxFsr3UpscalerContextDestroy(&other.context) == FFX_OK && FakeVulkan::Living() == 0);
}
