// The Frame rate cap row in frames a second. The menu file and KYTY_FLIP_RATE hold how many refreshes a frame stays on screen at least, less one
// (0, 1, 2); what that comes to depends on the rate the title has now, which it can change during play.
#pragma once
#include "graphics/picture/control/imageOptions.h"

#include <string>

namespace Picture::Control {

// `cap`: 0, 1 or 2. 59 and 119 Hz are the whole parts of 59.94 and 119.88 and count as 60 and 120. 0: the rate is not known.
int CapFps(int refresh_hz, int cap);
// 40 frames a second: 25 ms by time, not by refreshes (Vrr::CAP_40, `KYTY_FLIP_RATE=40`).
inline constexpr int kCap40 = 3;
// Up to 120 beside the title's 60 vblanks (Vrr::CAP_UNLOCKED, `KYTY_FLIP_RATE=unlocked`).
inline constexpr int kCapUnlocked = 4;
// The row's option for a cap, and the cap of an option: the options go down in frames, the numbers do not.
int CapOption(int cap);
int CapAt(int option);
// Whether 40 is one of the choices: not where the screen cannot show it evenly, and not in a title's 120 Hz mode, whose every third refresh is that.
bool Offers40(const DisplayState& disp);
// 40 was chosen for another screen, and this one cannot hold it: the next lower cap in whole refreshes runs.
bool Lacks40(int cap, const DisplayState& disp);
// Whether Unlocked is one of the choices: where the screen can do it, also while something the player can change holds it at 60. Not in a title's 120 Hz mode.
bool OffersUnlocked(const DisplayState& disp);
// What holds Unlocked now, as a reason code; empty: nothing does.
std::string UnlockedHeldBy(const DisplayState& disp);
// The next choice up (`step` > 0) or down the row, past those that are not offered.
int StepCap(int cap, int step, const DisplayState& disp);
// "30 fps", "Game (30 fps)", "Unlocked (now 60 fps)"; the catalog's words where the rate is not known. `cap` as ImageSettings::fps_cap.
std::string CapLabel(int cap, const DisplayState& disp);
// The text under the row, for the settings that run.
// Empty: Unlocked is chosen and something holds it. The option's reason or note (UnlockedHeldBy) says it all.
std::string CapDescription(const ImageSettings& s, const DisplayState& disp);

} // namespace Picture::Control
