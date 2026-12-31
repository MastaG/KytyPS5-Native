#ifndef EMULATOR_SRC_GRAPHICS_GUEST_GPU_PSSR_H_
#define EMULATOR_SRC_GRAPHICS_GUEST_GPU_PSSR_H_

#include "graphics/guest_gpu/gpu_defs.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace Libs::Graphics::Pssr {

enum Flags : uint32_t {
	kReverseDepth = 1u << 0, // depth 1 is near
	kAutoExposure = 1u << 1,
	kReset        = 1u << 2, // the history is discarded
	kSpatialOnly  = 1u << 3, // the inputs fit no temporal upscaler
};

// Zeroed depth, motion and exposure descriptors are absent inputs. Motion vectors times
// motion_scale are render-resolution pixels to the previous frame, y down, without jitter;
// jitter is how far the camera moved the picture in pixels, y down: the scene at p is drawn at p + jitter (the third column of the
// title's own projection says so: Picture::Adapters::Pssr::MatchProjection).
struct Request {
	uint32_t output[8];
	uint32_t input[8];
	uint32_t width;
	uint32_t height;
	uint32_t depth[8];
	uint32_t motion[8];
	uint32_t exposure[8];
	uint64_t context; // owner of the history
	uint32_t x;
	uint32_t y;
	float    jitter[2];
	float    motion_scale[2];
	float    pre_exposure;
	uint32_t flags;
};

constexpr uint32_t RequestDwords = sizeof(Request) / sizeof(uint32_t);
static_assert(sizeof(Request) == 208);

// ---- Packet version 2: the Request, then an Extension -----------------------------------------------------------
// The R_PSSR NOP carries the Request in its first RequestDwords body dwords (version 1). When the command space the
// title reserved holds it, the libraries append an Extension: every dispatch input and field the Request has no
// room for, exactly as the title passed it, and what the library found about each. A reader takes it only when the
// body is long enough and its magic and size match (ParsePacket), so a version 1 packet stays valid everywhere.
//
// The names follow libPsml.cpp's parameter structs. The offsets are what both of this tree's sources agree on (those
// structs' static asserts and tools/upscaler-scan's PSML_ABIS catalogue, checked against the stores in PPSA38500's and
// other titles' executables); what previous_depth, particle_mask/particle_bits, encoding, sharpness and color_space MEAN is not
// established by any vendor source available here. They are carried for diagnostics and for a later backend that can prove them.
//
// What the older library's dispatch has besides, as two titles compute it (PPSA01341 01.007.000 and PPSA21564 01.019.000, read in their code):
// - depth_range: the near and the far plane of the camera that the projection matrix beside them was made from.
// - motion_offset: added to motion * motion_scale, in pixels of the render size. PPSA21564 gives its jitter minus its jitter of the dispatch before: with that
//   its vectors, which hold the camera's jitter, lose it. PPSA01341, whose vectors hold none, gives zero.
// - motion_gamma: 1 in both, whose vectors are linear in pixels. No title is known with another one.
// - particle_mask, previous_depth: made by shaders outside their executables; how a value counts is not known.
enum class Source : uint32_t { Unknown = 0, Psml = 1, PsmlLegacy = 2, Mfsr2 = 3 };

// What the route file of a title says of its packets (loader/pssrUnlockFile.h, "inputs"). Without a word of it a packet has to be of the plain form: the newer
// library's, reversed depth, motion without the camera's jitter and without a curve, no image that Kyty cannot pass on.
struct PacketForm {
	Source source                  = Source::Mfsr2; // the call that makes them
	bool   standard_depth          = false;         // 0 is near
	bool   jitter_in_motion        = false;         // the vectors hold the camera's jitter, and motion_offset takes it out again
	float  motion_gamma            = 0.0f;
	bool   mask_left_out           = false; // it gives a reactive mask, and a previous depth: the upscalers do without them
	bool   previous_depth_left_out = false;
	bool   output_exposed          = false; // what comes after it takes the output for multiplied by the exposure that the packet gives, which no upscaler here does
};

// What the title gave (a non-null descriptor, a field away from its neutral value).
enum Present : uint32_t {
	kHasPreviousDepth = 1u << 0,
	kHasParticleMask  = 1u << 1,
	kHasVrLookup      = 1u << 2,
	kHasMotionOffset  = 1u << 3,
	kHasMotionGamma   = 1u << 4, // neither 0 nor 1
	kHasDepthRange    = 1u << 5, // not (0, 0)
	kHasSharpness     = 1u << 6, // not 0
	kHasParticleBits  = 1u << 7,
	kHasEncoding      = 1u << 8, // not 0 (0 is linear)
	kHasColorSpace    = 1u << 9, // the context's color_space is known
	kHasPreviousJitter = 1u << 10, // previous_jitter holds the jitter of the context's dispatch before this one
};

// What the library found wrong with an input or field. A flagged optional input is kept in the packet as passed (for
// the diagnostics) but must not be used; a non-finite jitter, motion scale or pre-exposure also sets kSpatialOnly.
enum Issue : uint32_t {
	kDepthInvalid           = 1u << 0,  // present, but not a 2D image holding the render rectangle
	kMotionInvalid          = 1u << 1,
	kExposureInvalid        = 1u << 2,  // present, but not a 2D image
	kPreviousDepthInvalid   = 1u << 3,
	kParticleMaskInvalid    = 1u << 4,
	kInputAliasesOutput     = 1u << 5,  // an optional input's image starts where the output's does
	kNonFiniteJitter        = 1u << 6,
	kNonFiniteMotionScale   = 1u << 7,
	kNonFinitePreExposure   = 1u << 8,
	kNonFiniteDepthRange    = 1u << 9,
	kNonFiniteSharpness     = 1u << 10,
	kNonFiniteMotionOffset  = 1u << 11,
	kNonFiniteMotionGamma   = 1u << 12,
};

constexpr uint32_t ExtensionMagic = 0x32525350u; // "PSR2"
struct Extension {
	uint32_t magic;       // ExtensionMagic
	uint32_t dwords;      // ExtensionDwords
	uint32_t source;      // Source
	uint32_t title_flags; // the dispatch's flags word as the title passed it
	uint32_t present;     // Present
	uint32_t issues;      // Issue
	uint32_t previous_depth[8];
	uint32_t particle_mask[8];
	float    motion_offset[2];
	float    motion_gamma;
	float    depth_range[2];
	float    sharpness;
	uint32_t particle_bits;
	uint32_t encoding;
	uint32_t color_space;    // Mfsr2 context's color_space (Present::kHasColorSpace)
	uint32_t context_width;  // the context's output size
	uint32_t context_height;
	uint32_t context_generation; // Kyty-owned serial, distinguishes a reused mfsr2 context slot (0 in older v2 packets)
	uint32_t dispatch_id; // HLE sequence, distinct from the tracker id and video flip number
	uint32_t title_reset; // before the first-dispatch reset is added
	uint32_t output_width; // what this dispatch writes, where that is less than the context's output (OutputSize); 0: the context's
	uint32_t output_height;
	float    previous_jitter[2]; // Present::kHasPreviousJitter
};
constexpr uint32_t ExtensionDwords = sizeof(Extension) / sizeof(uint32_t);
static_assert(sizeof(Extension) == 160);
// Body dwords of each version (the header dword comes before).
constexpr uint32_t PacketBodyV1 = RequestDwords;
constexpr uint32_t PacketBodyV2 = RequestDwords + ExtensionDwords;

// Reads a packet body of `dwords` dwords: false when it cannot hold a Request (the caller's error); *has_extension
// tells whether a well-formed Extension followed (else *extension is zeroed).
inline bool ParsePacket(const uint32_t* body, uint32_t dwords, Request* request, Extension* extension,
                        bool* has_extension) {
	*has_extension = false;
	std::memset(extension, 0, sizeof(*extension));
	if (body == nullptr || dwords < PacketBodyV1) {
		return false;
	}
	std::memcpy(request, body, sizeof(*request));
	if (dwords >= PacketBodyV2) {
		Extension e;
		std::memcpy(&e, body + RequestDwords, sizeof(e));
		if (e.magic == ExtensionMagic && e.dwords == ExtensionDwords) {
			*extension     = e;
			*has_extension = true;
		}
	}
	return true;
}

// Whether w x h is a smaller output of the same shape as `full`, and none below what the mfsr2 library makes shared resources for (960x540). A title that sets its
// render size itself asks for such an output, too: PPSA03671 writes 2560x1440 with a 3840x2160 context, and can make a context of that size.
inline bool SmallerOutput(uint32_t w, uint32_t h, uint32_t full_w, uint32_t full_h) {
	return w >= 960 && h >= 540 && w < full_w && h < full_h && uint64_t {w} * full_h == uint64_t {h} * full_w;
}
// What a dispatch into an image of w x h writes: all of a smaller output's image, else the context's size (an image that is too small for it is refused then).
inline std::pair<uint32_t, uint32_t> OutputSize(uint32_t context_w, uint32_t context_h, uint32_t w, uint32_t h) {
	return SmallerOutput(w, h, context_w, context_h) ? std::pair {w, h} : std::pair {context_w, context_h};
}
inline std::pair<uint32_t, uint32_t> OutputOf(const Extension& e) {
	return e.output_width != 0 ? std::pair {e.output_width, e.output_height} : std::pair {e.context_width, e.context_height};
}

inline bool IsColorFormat(Prospero::BufferFormat format) {
	switch (format) {
		case Prospero::BufferFormat::k11_11_10Float:
		case Prospero::BufferFormat::k10_11_11Float:
		case Prospero::BufferFormat::k16_16_16_16Float: return true;
		default: return false;
	}
}

inline bool Finite2(const float (&v)[2]) {
	return std::isfinite(v[0]) && std::isfinite(v[1]);
}

} // namespace Libs::Graphics::Pssr

#endif // EMULATOR_SRC_GRAPHICS_GUEST_GPU_PSSR_H_
