// The lines of a game's menu file (KEY=value), and the one-time move of its former keys to today's.
#pragma once
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace Picture::Control {

using MenuLines = std::vector<std::pair<std::string, std::string>>;
// KYTY_UPSCALER_SHARPNESS and KYTY_POSTFX_SHARPEN become KYTY_SHARPEN; KYTY_UPSCALE_PRESET becomes KYTY_RENDER_RESOLUTION, as PresetChoice
// (optionValues.h) gives it, where the PS5 render height `ps5_h` is known (0: not); "dynamic" becomes "game". A preset that cannot be said in the new
// key keeps its line. A line under the new key wins over the former ones, which are dropped.
// False, and the lines as they were, when there is nothing to move.
bool MigrateMenu(MenuLines* lines, int ps5_h);

// The keys of frame generation's rows under Advanced: MAKO FG's variant, one picture ahead, MAKO FG's HUD mask, the pacing's lead, the size of HelixSR's pictures.
inline constexpr std::array<const char*, 5> kFrameGenKeys {"KYTY_MAKO_FG_VARIANT", "KYTY_FRAMEGEN_DRAW_AHEAD", "KYTY_MAKO_FG_HUD_MASK", "KYTY_FRAMEGEN_PACE_LEAD",
                                                             "KYTY_HELIXSR_FG_SIZE"};
// What two of them were called while MAKO FG alone was paced (until 2026-12-23): read where the new line is not there. "": it never had another name.
inline constexpr std::array<const char*, 5> kFrameGenFormerKeys {"", "KYTY_MAKO_FG_DRAW_AHEAD", "", "KYTY_MAKO_FG_PACE_LEAD", ""};
// Their lines for these values; "": none. Under both names where there are two, so that a player who goes back to a Kyty from before that finds what he chose. For one
// release: with the one after the first that has the new names this writes kFrameGenKeys alone, here and in the plugin (main.py, set_image_option). (A choice that the
// older Kyty then changes is under its name alone, and the new one counts on the way forward.)
MenuLines FrameGenLines(const std::array<std::string, 5>& values);

} // namespace Picture::Control
