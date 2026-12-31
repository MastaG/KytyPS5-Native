// The upscaler's side of the translator, played by FrameLedgerStampTests.cpp for all of frame_ledger_hooks_tests: what it answers next.
#pragma once
#include "graphics/picture/run/record.h"

#include <cstdint>
#include <vector>

struct TestUpscaler {
	bool                     hit = false;
	Picture::Run::Boundary boundary;
	std::vector<uint32_t>    picture = std::vector<uint32_t>(8, 0); // T#
	uint32_t                 w = 0, h = 0;                            // the part in use
	uint64_t                 raster_taa = 0;                          // a TAA that is a draw: its pixel shader
	uint64_t                 last_pass = 0;                           // each full-screen draw is a last pass, and this the table it is given; 0: none is
	uint64_t                 images_done = 0;                         // where the GPU writes that it is through a frame's work with the upscaler's images; 0: nowhere
	uint32_t                 asked = 0;                               // how often such a draw was asked about
};
extern TestUpscaler g_up;
