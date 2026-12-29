// KYTY_FRAMEGEN_HELIXSR=1 (off by default, a trial): "FSR 3 FG (2x)" is made by HelixSR's frame generation, by the upscalers' helper in a
// mode and a process of its own (upscale/helperProcess.h). Its library: dlls/hlx-fg/nvngx_dlssg.dll under KYTY_HLX_HOME, which the run script takes from the HelixSR release.
#pragma once
#include "graphics/picture/framegen/helix/settings.h"

#include <string>
#include <vector>

namespace Picture::Control {

bool                               HelixFrameGenAsked(); // read once. Any thread
Picture::FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>& environment); // Kyty's own, NAME=value, which the program gets too

} // namespace Picture::Control
