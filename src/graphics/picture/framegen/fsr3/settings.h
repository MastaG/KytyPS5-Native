// How the FSR 3 generator runs, as its maker sets it; the values here are the ones without any switch. control/fsr3Settings reads them from
// the environment.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::FrameGen::Fsr3 {

// Pictures of one moment on disk (frameDump.h), to look at what the generator read and made.
struct DumpSettings {
	std::string         dir;                // where to; empty: no dumps
	std::vector<double> at_seconds {90.0};  // since the emulator's start, ascending
	int                 frames = 3;         // consecutive ones each time
};

struct Settings {
	// Optical flow looks at the frame at this fraction of its width and height: 2 or 4.
	uint32_t flow_divisor = 2;
	// Fixed 2x (dmorazasanchez, a49d9386c): optical flow samples the frame itself at its own grid, with the filter a blit would use, instead of a
	// small copy made every frame: one blit, its barriers and an image (8 MiB at 4K) less. The dynamic cadence always makes the copy: there
	// the frame is a transfer source while optical flow runs.
	bool flow_from_frame = true;
	// The game's motion vectors are checked against the pictures (motionCheck.h): at fixed 2x, and at the dynamic cadence, where nobody has
	// measured or looked at it yet.
	bool motion_check = true, motion_check_dynamic = false;
	// The check's small copy of the frame is scaled from optical flow's copy where that is large enough, a quarter of the reads at divisor 2
	// (dmorazasanchez, 4ef35f53). Two filter steps instead of one, so not the same bits. Never together with flow_from_frame.
	bool check_from_flow_copy = false;
	// Frames higher than this are generated at this height and scaled back up: 720, 1080 or 1440; 0: at their own size.
	uint32_t working_height = 0;
	bool working_exact = false; // KYTY_FRAMEGEN_WORKING_EXACT=1: scaled back up by whole pixels where the sizes allow it

	// Colours, weights and masks of the pass that puts the frame together are 16-bit floats (Kyty's; AMD's FP16 option changes nothing in these
	// passes). Positions, vectors and depth never are.
	bool half_precision = true;
	// That pass reads the pictures through the texture filter: 4 reads a pixel in place of 16 single ones blended by hand.
	bool filtered_reads = true;
	// How much of a place neither frame shows is filled in from around it, kept for each pixel in an image of its own, as in AMD's HLSL shaders, or
	// in the picture's alpha. That has 4 steps in a 10-bit picture and as many as the image, 256, in an 8-bit one.
	enum class FillImage : uint8_t { Never, TenBit, Always } fill_image = FillImage::TenBit;

	// Where the generated frame falls back to the current one (FfxFrameInterpolationDispatchDescription::kytyLocal):
	// where the two frames differ too much, from local_low to local_high of relative luma, at this strength (0: off);
	float local_strength = 1.0f, local_low = 0.10f, local_high = 0.30f;
	bool  edge     = true; // at the screen's edge;
	bool  occluder = true; // at the edge of a still occluder over fast ground;
	bool  steady   = true; // with the steadier mask for the first of these.

	bool hud_moves = false; // HUD elements go with the scene, for the memory it takes (Generator::SetHudMoves turns it on)

	// Its commands can go to the presenter's own compute queue: pictures are scaled by a compute pass, and what it makes belongs to both queues. (Asked for
	// by default, KYTY_FRAMEGEN_FSR3_OWN_QUEUE; who makes the generator knows whether there is such a queue.)
	bool own_queue = false;

	DumpSettings dump;
};

} // namespace Picture::FrameGen::Fsr3
