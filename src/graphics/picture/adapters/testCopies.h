// The images of a frame copied into a buffer of Kyty's own, in rows without tiling. For the test modes, which write something of it back and so check the
// copies through a game's descriptors without an upscaler; and for a dump beside an upscaler (run/dump.h).
#pragma once
#include "graphics/picture/adapters/frameCommands.h"

namespace Picture::Adapters {

enum class TestMode : uint8_t {
	Probe,       // copied out only: every image, also the two that the game's FSR 3 makes itself
	Roundtrip,   // the output copied out and back: the picture must not change
	Passthrough, // the colour input written as the output, where both have one size and format
};
// `buffer_va`: where the buffer is that `planes` lie in. What comes back goes behind the gate, as an upscaler's picture does. Returns the
// images that were left out because they do not fit, a bit for each role.
uint32_t EmitTestCopies(Gpu::Words& before, Gpu::Words& after, FrameTables& at, const CapturedFrame& s, const Planes& planes, const FitRules& rules,
                        uint64_t buffer_va, TestMode mode);

// A frame that an upscaler takes (CheckFit): the images it is given, as the game has them, and its own output image, which holds its answer to an earlier frame
// then: the next one is made behind the gate. `dump`: which one of SetId::Dump's.
void EmitDumpCopies(Gpu::Words& out, const Gpu::ControlPage& page, bool compute_ring, const CapturedFrame& s, const UpscalerImages& of, uint64_t buffer_va, unsigned dump);

} // namespace Picture::Adapters
