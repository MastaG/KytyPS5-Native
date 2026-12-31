// What an option costs, from the catalog's measurements: memory by render and output size, and the sentence under the option.
#pragma once
#include "graphics/picture/control/optionRows.h"
#include "graphics/picture/control/optionValues.h"

#include <cstdint>
#include <string>

namespace Picture::Control {

// The upscaler's memory (MiB) at a render and output height. `fit`: sized to the job, else the layout for 4K at every size (not of one in the game's frame: it has none). -1: the game's own, or
// not measured (HLX FSR 4.1.2 Full).
int UpscalerMiB(UpscalerKind u, int render_h, int output_h, bool fit);
// The same for the question whether it fits beside the game, which needs a figure: one that is not measured counts as the one that
// the catalog names for it (HLX FSR 4.1.2 Full as Lite, whose helper and image sizes it shares).
int UpscalerNeedMiB(UpscalerKind u, int render_h, int output_h, bool fit);
// What Kyty's own images take beside an upscaler that works in the game's frame at its last pass (Upscaler::MakeLastPassImages): depth and motion of the scene, and the
// picture, which has the format of the scene that the pass takes (Title::LastPassScene). With a game's PSSR there are none.
int LastPassImagesMiB(int render_h, int output_h, uint32_t scene_format);
// What an option costs on this title: its time where it was measured at the output height `output_h` (HLX DLSS: on the backend it runs on, D3D12 or
// Vulkan), and its measured memory, else `mib` (-1: not known; frame generation: TitleCaps::framegen_mib). "" when nothing is known: another title's numbers are not shown.
std::string CostText(RowKey k, const char* value, const std::string& title_id, int output_h, int mib = -1, bool hlx_vulkan = false);

} // namespace Picture::Control
