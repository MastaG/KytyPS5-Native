#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREVALUES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREVALUES_H_

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/link/sizes.h"
#include "protocol/wishes.h"

#include <cstdint>

namespace Libs::Link {

// One picture of the title's (or a layer over it) for the app, and what the shader is told of it: the same for the draws (picturePass.h) and for the compute pass
// (pictureCompute.h), whatever format the app's picture has.
struct PictureToMake {
	vk::ImageView view; // in eShaderReadOnlyOptimal
	Size          size;
	uint32_t      flags = 0; // the shader's: VideoOutSourceFlags, 1 premultiplied alpha, 16 opaque
	KytyLink::SdrLook look = {}; // where SDR is made of it
};

// gpu_video_out_overlay.frag's push constants with LINK_PICTURE.
struct PictureValues {
	uint32_t flags  = 0;
	uint32_t taps_x = 1, taps_y = 1;
	float    step_x = 0.0f, step_y = 0.0f;
	float    sdr_white = 0.0f;
	uint32_t tone      = 0;
};

// `hdr`: the app's picture is PQ. `shown`: so large the title's becomes in it.
[[nodiscard]] inline PictureValues ValuesOf(const PictureToMake& source, bool hdr, Size shown) {
	return {.flags  = source.flags | (hdr ? 2u : 0u), // (KYTY_HDR_TO_SDR is for the TV)
	        .taps_x = Taps(source.size.width, shown.width),
	        .taps_y = Taps(source.size.height, shown.height),
	        .step_x = 1.0f / static_cast<float>(shown.width),
	        .step_y = 1.0f / static_cast<float>(shown.height),
	        .sdr_white = static_cast<float>(source.look.white_nits),
	        .tone      = static_cast<uint32_t>(source.look.tone)};
}

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PICTUREVALUES_H_
