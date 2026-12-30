#ifndef EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_
#define EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_

namespace Libs::LinkSteam {

// `kyty_emulator --link-steam`: KytyLink's entry "Steam" while it runs (steamEntry.h). KytyLink's service begins it. The program's status. A build without it says so and gives 1.
int Main();

inline constexpr char ENTRY_ID[] = "STEAM"; // KytyLink::TitleId of the entry
[[nodiscard]] bool    IsInThisBuild();
[[nodiscard]] bool    IsSteamInFront(); // its own page is what gamescope shows: Steam is there, however short a time ago it was started

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STEAMPROGRAM_H_
