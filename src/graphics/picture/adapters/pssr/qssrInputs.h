// A PSSR packet as a picture for the QSSR library, which is PSSR 2. A packet of that has the same numbers for the same things, so all goes over as the game gave it:
// encoding, particle mask and offsets too, for which the other upscalers refuse a packet (UpscalerContract). Whether the library can take them is inputs.h's to say.
//
// A packet of the older library, on a title's route that says what it holds (packetForm.h): the same images and numbers, its flags in the newer places, and the motion
// offset, which stands in both behind the motion scale. Its mask stays out: the newer library reads the bits of one (particle_bits), and nobody knows of the older
// title's 8-bit value that it has them. Its previous depth too: the newer library has no place for one.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <string>

#include "graphics/guest_gpu/pssr.h"
#include "graphics/picture/adapters/pssr/packetForm.h"
#include "graphics/picture/upscale/qssr/inputs.h"

namespace Picture::Adapters::Pssr {

// Empty: `out` is the packet's picture. Else why it cannot be one. The output is the game's: a caller with an image of its own puts that in its place. Whether the
// history begins anew is apart (Request::flags, kReset), and so is the color space, which belongs to a context (Extension::color_space).
inline std::string QssrInputs(const Libs::Graphics::Pssr::Request& r, const Libs::Graphics::Pssr::Extension& e, Upscale::Qssr::Inputs* out,
                              const Libs::Graphics::Pssr::PacketForm& form = {}) {
	namespace Packet = Libs::Graphics::Pssr;
	constexpr uint32_t kDilatedMotion = 1u << 2u, kSharpen = 1u << 3u; // of the game's flags; the first two are Packet::Flags'
	constexpr uint32_t kKnownFlags = Packet::kReverseDepth | Packet::kAutoExposure | kDilatedMotion | kSharpen;
	// (Numbers that are not finite are looked at below, where an endless far plane is none of them.)
	constexpr uint32_t kImageIssues = Packet::kDepthInvalid | Packet::kMotionInvalid | Packet::kExposureInvalid | Packet::kParticleMaskInvalid | Packet::kInputAliasesOutput;
	if (const char* why = FormTrouble(r, e, form); why != nullptr) return why;
	const bool     older = form.source != Packet::Source::Mfsr2;
	const uint32_t flags = GamesFlags(e);
	if (!older && (flags & kDilatedMotion) != 0) return "this game's motion data is at output size";
	if ((flags & ~kKnownFlags) != 0) return "the game asks for something that is not known here";
	if ((e.issues & kImageIssues) != 0) return "one of the game's images does not fit the picture";

	const auto words = [](const uint32_t (&from)[8]) {
		Upscale::Qssr::Inputs::Image to;
		std::copy(std::begin(from), std::end(from), to.begin());
		return to;
	};
	*out                = {};
	out->output         = words(r.output);
	out->color          = words(r.input);
	out->motion         = words(r.motion);
	out->depth          = words(r.depth);
	out->exposure       = words(r.exposure);
	if (!older) out->particle_mask = words(e.particle_mask);
	out->x              = r.x;
	out->y              = r.y;
	out->render         = {r.width, r.height};
	out->jitter         = {r.jitter[0], r.jitter[1]};
	out->motion_scale   = {r.motion_scale[0], r.motion_scale[1]};
	out->motion_offset  = {e.motion_offset[0], e.motion_offset[1]};
	out->pre_exposure   = r.pre_exposure;
	out->near_plane     = e.depth_range[0];
	out->far_plane      = e.depth_range[1];
	if (e.encoding > UINT8_MAX || e.particle_bits > UINT8_MAX) return "the game asks for something that is not known here";
	out->encoding       = static_cast<uint8_t>(e.encoding);
	out->particle_bits  = static_cast<uint8_t>(e.particle_bits);
	out->reversed_depth = (flags & Packet::kReverseDepth) != 0;
	out->auto_exposure  = (flags & Packet::kAutoExposure) != 0;
	out->sharpen        = (flags & kSharpen) != 0;
	out->sharpness      = e.sharpness;
	return {};
}

} // namespace Picture::Adapters::Pssr
