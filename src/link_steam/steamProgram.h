#ifndef EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_
#define EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_

namespace Libs::LinkSteam {

// `kyty_emulator --link-steam`: KytyLink's entry "Steam" while it runs (steamEntry.h). KytyLink's service begins it. The program's status. A build without it says so and gives 1.
int Main();

inline constexpr char ENTRY_ID[] = "STEAM"; // KytyLink::TitleId of the entry
// All that it reads of its surroundings, and so all that the service hands on to it. The secret for tests is not among them: nobody gets in here by that.
inline constexpr const char* READS[] = {"KYTY_KYTYLINK_SOUND", "KYTY_KYTYLINK_PADS", "KYTY_KYTYLINK_HDR", "KYTY_KYTYLINK_COLOUR", "KYTY_KYTYLINK_BUSY", "XDG_CONFIG_HOME"};
[[nodiscard]] bool    IsInThisBuild();
[[nodiscard]] bool    IsSteamInFront(); // its own page is what gamescope shows: Steam is there, however short a time ago it was started

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_
