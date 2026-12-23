// Who takes its memory first where both stages, the upscaler and frame generation, want to start, and who gives it back first.
#pragma once
#include <cstdint>

namespace Picture::Memory {

// The upscaler. A picture can do without the frames made between, a game that waits for its upscaler cannot be judged at all; and the upscaler's
// server takes most of its memory with the trial that ends its start, so what is free before that says nothing about what will be. So frame generation asks
// only when the upscaler runs, and one that runs gives its memory back when the upscaler starts, which waits for that.
//
// In play, when the system runs short (memory/pressure.h), frame generation goes first, for the same reason, and the upscaler only when that was not enough
// (SecondPressure). Frame generation comes back by itself (memory/pauseRule.h). The upscaler does not, before the player chooses one again: where memory ran short in
// the runs measured it stayed short, a start takes seconds in which the memory is shared with a program that loads, and the picture changes its look each time.
//
// The guide buffer of a calibration (framegen/stage.h) is no third claim. It does not ask here: no upscaler starts before the calibration has
// ended, so it would wait for the one that waits for it. Once it has ended the buffer counts as frame generation's until it has gone.
enum class Stage : uint8_t { Upscaler, FrameGen };
struct Claims {
	bool upscaler_ahead = false; // its start is ahead or under way; not when it cannot start here
	bool framegen_holds = false; // frame generation has memory, or is giving it back
};
constexpr bool MayTake(Stage who, const Claims& now) {
	return who == Stage::Upscaler ? !now.framegen_holds : !now.upscaler_ahead;
}

} // namespace Picture::Memory
