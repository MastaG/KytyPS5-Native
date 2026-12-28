// What the rest of the presenter asks of frame generation, without its generators. Any thread.
#pragma once

namespace Libs::Graphics::FrameGen {

// The in-game setting is on (NativeUpscaler::FrameGen; KYTY_FRAMEGEN), whether it runs or not.
[[nodiscard]] bool Enabled();
// It makes pictures now: not while it waits, is paused or has failed.
[[nodiscard]] bool Runs();
// How long each of the game's frames stands at least, in seconds, for a picture to fit between two (2x: framegen/gameHold.h). 0: it is not held.
[[nodiscard]] double GameHeld();
void                 HoldGame(double seconds);
// VideoOut, at a flip of the TV's port: the game's frame was done at `ready` and is taken at `taken`, in monotonic seconds, and at least `least` lie between two flips. How long the last one took:
// Picture::FrameGen::GameWork; 0: not known.
void                 NoteGameFrame(double ready, double taken, double least);
[[nodiscard]] double GameWork();

} // namespace Libs::Graphics::FrameGen
