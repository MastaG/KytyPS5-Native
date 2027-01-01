// AMD FidelityFX's part: optical flow and frame interpolation on one Vulkan backend, and the five images the two share. A call FidelityFX
// refuses ends the generator (Health) and gives false.
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/report.h"
#include "graphics/picture/framegen/fsr3/settings.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_frameinterpolation.h>
#include <FidelityFX/host/ffx_opticalflow.h>

#include <array>
#include <cstdlib>
#include <memory>

namespace Picture::FrameGen::Fsr3 {

// How FidelityFX is told of an image, SHADER_READ_ONLY_OPTIMAL. `lasting`: it lives as long as the contexts, so its view is made once.
FfxResource ReadResource(const OwnedImage& image, const wchar_t* name, bool lasting);
FfxResource ReadResource(const Target& frame, const wchar_t* name);
FfxResource WriteResource(const Target& frame, const wchar_t* name); // GENERAL

// How the frames' colours are encoded: PQ, or SDR, as sRGB or linear.
struct Encoding {
	bool pq = false, linear = false;
};
float MaxLuminance(Encoding e); // as FidelityFX is told

class FidelityFx {
public:
	// `local`: Fallbacks(settings). `half`: with 16-bit floats (Settings::half_precision), if the device has them.
	// `filtered_reads`, `fill_image`: Settings'.
	FidelityFx(GraphicContext& graphics, Health& health, std::array<float, 3> local, bool half, bool filtered_reads, Settings::FillImage fill_image, Queues queues)
	    : g(graphics), health(health), local(local), half(half && graphics.shader_float16_enabled), filtered_reads(filtered_reads),
	      fill_image(fill_image), queues(queues) {}

	struct Sizes {
		vk::Extent2D frame, guides, flow; // the guides': the largest there will be
		vk::Format   format = vk::Format::eUndefined;
		bool         pq     = false;
		uint32_t     depth  = 0; // GuideSource::depth_flags
	};
	[[nodiscard]] bool Make(const Sizes& sizes); // false: nothing is left
	void               Free();                   // once the GPU is idle
	bool               Made() const { return created; }
	bool               Half() const { return half; }

	// The steps of a frame, in this order. `id` is FidelityFX's number of the pair of frames, one more at each.
	[[nodiscard]] bool StorePrevious(vk::CommandBuffer command, const FfxResource& previous); // only before a pair made with keep_previous
	[[nodiscard]] bool Prepare(vk::CommandBuffer command, const Guides& guides, const FfxResource& depth, const FfxResource& motion, uint64_t id);
	[[nodiscard]] bool Flow(vk::CommandBuffer command, const FfxResource& color, Encoding encoding, bool reset);
	struct Frame {
		FfxResource real {}, without_hud {}, output {}; // without_hud: empty if there is none
		uint64_t    id            = 0;
		bool        reset         = false;
		float       phase         = 0;     // where between the two frames; 0: in the middle
		bool        keep_previous = false; // several frames are made of this pair: StorePrevious moves on, not this call
	};
	[[nodiscard]] bool Interpolate(vk::CommandBuffer command, const Guides& guides, const Frame& frame, Encoding encoding);

private:
	bool MakeBackend();
	bool MakeContexts(const Sizes& sizes);
	bool MakeShared();

	struct AlignedFree {
		void operator()(uint8_t* p) const { std::free(p); }
	};

	GraphicContext&            g;
	Health&                    health;
	const std::array<float, 3> local;
	const bool                 half, filtered_reads;
	const Settings::FillImage  fill_image;
	const Queues               queues;

	VkDeviceContext                          device_context {};
	std::unique_ptr<uint8_t, AlignedFree>    scratch; // the backend's own memory
	FfxInterface                             backend {};
	alignas(64) FfxOpticalflowContext        optical_flow {};
	alignas(64) FfxFrameInterpolationContext interpolation {};
	uint32_t                                 shared = 0; // the context that owns the images below
	FfxResourceInternal                      flow_vectors {}, scene_change {}, dilated_depth {}, dilated_motion {}, previous_depth {};
	bool                                     has_flow = false, has_interpolation = false, has_shared = false; // the contexts there are
	bool                                     created = false;                                                 // all of it
	Sizes                                    made_for;
};

} // namespace Picture::FrameGen::Fsr3
