// One frame's request to be upscaled as an adapter found it: the images by the game's own T#s, the numbers, and what the frame's way through
// the upscaler has decided about it so far.
#pragma once
#include <array>
#include <cstdint>
#include <iterator>

#include "graphics/picture/adapters/fsr3Description.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/frame.h"

namespace Picture::Adapters {

// The first seven are in the dispatch description (fsr3Description.h); the last two are FSR3's own prepare_inputs
// outputs (named UAV bindings of that job), captured only as a cross-check of the input reads.
enum Res : unsigned { kColor, kDepth, kMotion, kExposure, kReactive, kComposition, kOutput, kDilatedMotion, kDilatedDepth, kResCount };
inline constexpr unsigned    kSourceCount        = 7;
static_assert(std::size(Fsr3Description::kImages) == kSourceCount);
inline constexpr const char* kNames[kResCount]   = {"r_input_color_jittered", "r_input_depth",
                                             "r_input_motion_vectors", "r_input_exposure",
                                             "r_reactive_mask",        "r_transparency_and_composition_mask",
                                             "rw_upscaled_output", "rw_dilated_motion_vectors", "rw_dilated_depth"};

struct Resource {
	uint64_t              handle = 0;
	Gpu::Texture          t {};
	bool                  present = false;
};
// CapturedFrame::stage: up to 4 the jobs of a game's FSR 3 seen so far (4: all, or a TAA, which is one pass), then these.
inline constexpr uint32_t kLastPassStage = 5; // the game's last pass, which shows the upscaler's picture
inline constexpr uint32_t kPssrStage     = 6; // a PSSR packet
struct CapturedFrame {
	uint64_t                   id = 0, params = 0, packet = 0, shader = 0;
	uint32_t                   stage = 0;
	Resource                   raster_history; // second MRT, kept current for native-TAA fallback
	std::array<uint64_t, 4>    job_packets {}; // each verified job's DISPATCH_DIRECT in the guest command buffer
	int                        use_hlx = -1;   // decided once, at the first translated job: 1 HLX replaces FSR3
	bool                       passes_dropped = false; // its first passes were left out; the choice can change, or the memory come back, before the last one
	int                        fg_set  = -1;   // frame generation guide set written at this boundary
	bool                       gated   = true; // false: a guide copy only (no CPU-held gate, nothing to release)
	bool                       for_last_pass = false; // a TAA whose picture the last pass will show (composite/handover.h): its id is of a count apart
	bool                       keep_taa = false; // title constant flag requires keeping TAA this frame (e.g. auxiliary masks)
	bool                       compute_ring   = false; // the boundary is on a compute ring (KYTY_HLX_EARLY_RELEASE: not released early)
	bool                       released_early = false; // KYTY_HLX_EARLY_RELEASE: its rest went to the GPU at the helper's note
	// KYTY_PPSA38500_TEMPORAL: the TAA invocation's index, whether the early copies hold its depth/motion, and the live camera
	uint64_t                   source_id    = 0;
	bool                       early_guides = false, live_camera = false;
	Upscale::CameraPlanes      camera {};
	float                      pssr_range[2] {}; // (stage kPssrStage) the packet's depth_range, for FSR 3 FG's camera planes
	float                      pssr_fov = 0;     // (stage kPssrStage, KYTY_PSSR_FG_LIVE_FOV) the matched projection's vertical FOV
	uint32_t                   pssr_flags = 0; // (KYTY_NATIVE_PSSR=hlx-hdr, stage kPssrStage) the helper's creation flags
	uint32_t                   pssr_pack  = 0; // (stage kPssrStage) pssr_pack.s's mode bits for the colour copy (Pssr::PackMode); 0 copy4
	Gpu::Texture               pssr_exposure {}; // (KYTY_PSSR_TONEMAP_BRIDGE, mode bit kPackTonemap) the packet's 1x1 exposure image
	std::array<Resource, kResCount> res {};
	std::array<std::array<uint32_t, 2>, kResCount> dims {}; // this frame's packed extent per resource
	std::array<uint32_t, 4>    mv_view {}; // (taa.motion_reconstruction) the view constant buffer's V#, read at the TAA's dispatch
	Upscale::FrameNumbers n;
};

} // namespace Picture::Adapters
