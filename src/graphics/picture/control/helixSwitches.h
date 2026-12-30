// Where HelixSR's frame generation is, from the run script's environment: the upscalers' helper in a mode and a process of its own (upscale/helperProcess.h), and its
// library dlls/hlx-fg/nvngx_dlssg.dll under KYTY_HLX_HOME, which the run script takes from the HelixSR release; dlls/hlx-fg-full has it with the setting for
// pictures of the full size. KYTY_HELIXSR_FG_SIZE=half | full (the row "HelixSR FG picture size"; half by default).
#pragma once
#include "graphics/picture/framegen/helix/settings.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Picture::Control {

bool                               HelixFrameGenThere(); // looks for the files
Picture::FrameGen::Trouble         HelixMissing();       // what of them is not there; None: nothing
bool                               HelixFullSizeThere(); // likewise
// Any thread. The row changes it during play and counts HelixSizeEpoch up: another number is another choice for frame generation's stage, as with MakoVariant::Epoch.
bool                               HelixFullSize();
void                               SetHelixFullSize(bool full);
uint32_t                           HelixSizeEpoch();
bool                               HelixOneCopy(); // KYTY_HLX_FG_ONE_COPY=0: not (Settings::one_copy)
Picture::FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>& environment); // Kyty's own, NAME=value, which the program gets too

} // namespace Picture::Control
