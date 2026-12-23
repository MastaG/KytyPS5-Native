// The player's choices: from the start's settings, by the menu, by the game's own render size; and the menu's questions about them.
#pragma once

#include "graphics/picture/base/base.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

Mode GetMode();
Picture::Size LastOutput(); // ({0, 0}: not seen yet)
void ApplySharpen();
void ReportDynamicFrameGen();
void EnsureSettings();
bool CompositeRouteWanted(); // (the upscaler works at the game's last pass)
bool HlxFullMissing();
Control::ChangeFacts ChangeFacts();
void RenderAt(int level);

} // namespace NativeUpscaler
