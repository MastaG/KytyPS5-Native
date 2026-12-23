// The lines of a game's menu file (KEY=value), and the one-time move of its former keys to today's.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace Picture::Control {

using MenuLines = std::vector<std::pair<std::string, std::string>>;
// KYTY_UPSCALER_SHARPNESS and KYTY_POSTFX_SHARPEN become KYTY_SHARPEN; KYTY_UPSCALE_PRESET becomes KYTY_RENDER_RESOLUTION, as PresetChoice
// (optionValues.h) gives it for the PS5 render height `ps5_h` (0: not known); "dynamic" becomes "game". A preset that cannot be said in the new
// key keeps its line. A line under the new key wins over the former ones, which are dropped.
// False, and the lines as they were, when there is nothing to move.
bool MigrateMenu(MenuLines* lines, int ps5_h);

} // namespace Picture::Control
