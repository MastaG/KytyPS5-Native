// The two lines above the Home menu's Graphics rows: what runs, and what Kyty adds to the game's memory.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <string>

namespace Picture::Control {

// "Renders 1350p (75 %) → HLX FSR 4.1.2 Lite → 2160p · FG off · cap 60 fps". `s` and `plan` are the running ones; plan.fallbacks replaces the
// upscaler and the frame generation where another one runs.
std::string StatusLine(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp);
// "Memory ███████░░░ upscaler +450 MiB · 310 MiB left in this game's budget", with the change of the staged choice (`staged`, may be null).
// "" for a title without a known budget.
std::string MemoryLine(const Plan& now, const Plan* staged);

} // namespace Picture::Control
