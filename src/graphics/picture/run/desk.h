// A change of the player's choices during play, by the menu or by the automatic start: what has to stop, to start or to be forgotten for it.
#pragma once

#include <atomic>

#include "graphics/picture/control/optionValues.h"

namespace NativeUpscaler {

void FrameGenWhenSlow(Picture::Control::FrameGenMode fg, const std::atomic<int>& frames); // (KYTY_FRAMEGEN=auto. It waits: for a thread of its own)
void InputProven(); // (told by Picture::Run::Title, on a thread of its own)

} // namespace NativeUpscaler
