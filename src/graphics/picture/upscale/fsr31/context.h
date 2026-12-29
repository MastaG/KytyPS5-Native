// FidelityFX's FSR 3.1 upscaler: its context, its own memory, and its call.
#pragma once
#include "graphics/picture/upscale/fsr31/device.h"
#include "graphics/picture/upscale/fsr31/images.h"
#include "graphics/picture/upscale/wire.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <cstdlib>
#include <memory>

namespace Picture::Upscale::Fsr31 {

class Context {
public:
	// `half`: Settings::half_precision.
	Context(const Device& device, Images& images, bool half): device_(device), images_(images), half_(half) {}
	~Context() { Free(); } // the GPU must be idle
	Context(const Context&)            = delete;
	Context& operator=(const Context&) = delete;

	// For frames up to the layout's sizes, with the three images it leaves to us. Its pipelines take about a second. False: the log says why.
	bool               Make(const Wire::WireLayout& layout);
	[[nodiscard]] bool Made() const { return made_; }

	// Records FSR 3.1 over the six shared images. False: it refused, and the log says so.
	bool Record(VkCommandBuffer command, const Wire::WireFrame& f);

private:
	bool Did(FfxErrorCode e); // whether it was well; a lack of memory is noted
	bool MakeBackend();
	bool Create(const Wire::WireLayout& layout);
	bool MakeWorkingImages();
	void Free();

	struct AlignedFree {
		void operator()(void* p) const { std::free(p); }
	};

	const Device&                      device_;
	Images&                            images_;
	const bool                         half_;
	VkDeviceContext                    ffx_device_ {}; // the backend keeps its address
	std::unique_ptr<void, AlignedFree> scratch_; // the backend's own memory
	FfxInterface                       backend_ {};
	alignas(64) FfxFsr3UpscalerContext context_ {};
	bool                               made_ = false;
	bool                               told_ = false; // the first frame's camera, in the log
};

} // namespace Picture::Upscale::Fsr31
