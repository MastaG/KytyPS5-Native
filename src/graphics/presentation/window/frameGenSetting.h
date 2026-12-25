// What the rest of the presenter asks of frame generation, without its generators. Any thread.
#pragma once

namespace Libs::Graphics::FrameGen {

// The in-game setting is on (NativeUpscaler::FrameGen; KYTY_FRAMEGEN), whether it runs or not.
[[nodiscard]] bool Enabled();
// It makes pictures now: not while it waits, is paused or has failed.
[[nodiscard]] bool Runs();

} // namespace Libs::Graphics::FrameGen
