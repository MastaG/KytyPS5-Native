// Who takes its memory first where both stages, the upscaler and frame generation, want to start.
#pragma once
#include <cstdint>

namespace Picture::Memory {

// The upscaler. A picture can do without the frames made between, a game that waits for its upscaler cannot be judged at all; and the upscaler's
// server takes most of its memory with its first frames, so what is free before that says nothing about what will be. So frame generation asks
// only when the upscaler's first frame is back, and one that runs gives its memory back when the upscaler starts, which waits for that.
//
// The guide buffer of a calibration (framegen/stage.h) is no third claim. It does not ask here: no upscaler starts before the calibration has
// ended, so it would wait for the one that waits for it. Once it has ended the buffer counts as frame generation's until it has gone.
enum class Stage : uint8_t { Upscaler, FrameGen };
struct Claims {
	bool upscaler_ahead = false; // its start is ahead or under way, until its first frame is back; not when it cannot start here
	bool framegen_holds = false; // frame generation has memory, or is giving it back
};
constexpr bool MayTake(Stage who, const Claims& now) {
	return who == Stage::Upscaler ? !now.framegen_holds : !now.upscaler_ahead;
}

} // namespace Picture::Memory
