// The Frame rate cap row in frames a second. The menu file and KYTY_FLIP_RATE hold how many refreshes a frame stays on screen at least, less one
// (0, 1, 2); what that comes to depends on the rate the title has now, which it can change during play.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <string>

namespace Picture::Control {

// `cap`: 0, 1 or 2. 59 and 119 Hz are the whole parts of 59.94 and 119.88 and count as 60 and 120. 0: the rate is not known.
int CapFps(int refresh_hz, int cap);
// "30 fps", "Game's own (30 fps)"; the catalog's words where the rate is not known. `cap` as ImageSettings::fps_cap.
std::string CapLabel(int cap, const DisplayState& disp);
// The text under the row, for the settings that run.
std::string CapDescription(const ImageSettings& s, const DisplayState& disp);

} // namespace Picture::Control
