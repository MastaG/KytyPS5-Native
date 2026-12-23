// The test modes: the images of a frame copied into a buffer of Kyty's own, in rows without tiling, and something of it written back. They
// check the copies through a game's descriptors without an upscaler.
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

} // namespace Picture::Adapters
