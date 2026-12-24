// Who takes its memory first where both stages, the upscaler and frame generation, want to start, and who gives it back first.
#pragma once
#include <cstdint>

namespace Picture::Memory {

// The upscaler. A picture can do without the frames made between, a game that waits for its upscaler cannot be judged at all; and the upscaler's
// server takes most of its memory with the trial that ends its start, so what is free before that says nothing about what will be. So frame generation asks
// only when the upscaler runs. One that runs gives its memory back to the upscaler's start, which waits for that, but only once the start has found that this makes
// the room it needs. Else it goes on: it would go for nothing, and to come back it has to find more than it had (memory/returnRule.h).
//
// In play, when the system runs short (memory/pressure.h), frame generation goes first, for the same reason, and the upscaler only when that was not enough
// (SecondPressure). Both come back by themselves (memory/returnRule.h), the upscaler first: what frame generation holds counts as given back for it, and in the last
// seconds of its wait frame generation does not begin. For all of the wait it is not kept from running: that can be ten minutes, and what is too little for the
// upscaler can be enough for it.
//
// The guide buffer of a calibration (framegen/stage.h) is no third claim. It does not ask here: no upscaler starts before the calibration has
// ended, so it would wait for the one that waits for it. Once it has ended the buffer counts as frame generation's until it has gone.
enum class Stage : uint8_t { Upscaler, FrameGen };
struct Claims {
	bool upscaler_ahead = false; // its start is ahead or under way; not when it cannot start here
	bool upscaler_soon  = false; // it has lost its memory, and there has nearly been room for it for long enough: asked only of one that wants to start
	bool upscaler_takes = false; // its start has room together with what frame generation holds, and waits for that
	bool framegen_holds = false; // frame generation has memory, or is giving it back
};
constexpr bool MayTake(Stage who, const Claims& now) {
	return who == Stage::Upscaler ? !now.framegen_holds : !now.upscaler_ahead && !now.upscaler_soon;
}
constexpr bool FrameGenGivesWay(const Claims& now) { // one that runs
	return now.upscaler_takes;
}

} // namespace Picture::Memory
