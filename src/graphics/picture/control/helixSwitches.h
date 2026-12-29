// Where HelixSR's frame generation is, from the run script's environment: the upscalers' helper in a mode and a process of its own (upscale/helperProcess.h), and its
// library dlls/hlx-fg/nvngx_dlssg.dll under KYTY_HLX_HOME, which the run script takes from the HelixSR release.
#pragma once
#include "graphics/picture/framegen/helix/settings.h"

#include <string>
#include <vector>

namespace Picture::Control {

bool                               HelixFrameGenThere(); // looks for the files
Picture::FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>& environment); // Kyty's own, NAME=value, which the program gets too

} // namespace Picture::Control
