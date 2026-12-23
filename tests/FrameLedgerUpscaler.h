// The upscaler's side of the translator, played by FrameLedgerStampTests.cpp for all of frame_ledger_hooks_tests: what it answers next.
#pragma once
#include "graphics/native_gpu/nativeUpscaler.h"

#include <cstdint>
#include <vector>

struct TestUpscaler {
	bool                     hit = false;
	NativeUpscaler::Boundary boundary;
	std::vector<uint32_t>    picture = std::vector<uint32_t>(8, 0); // T#
	uint32_t                 w = 0, h = 0;                            // the part in use
	uint64_t                 raster_taa = 0;                          // a TAA that is a draw: its pixel shader
};
extern TestUpscaler g_up;
