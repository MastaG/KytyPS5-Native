// When the pictures of frame generation are shown, of every generator. Read once each.
//
//   KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick | smooth (default)   the dynamic cadence's clock: framegen/dynamicCadence.h
//   KYTY_FRAMEGEN_DYNAMIC_REAL=0                          a real frame is shown only close to its time, and pictures are made for all other vblanks: the same
//                                                         file (until 2026-12-28 the only way)
// At fixed 2x, framegen/realFramePace.h, PaceSettings:
//   KYTY_FRAMEGEN_PACE=0 | 1 | 2 (default)                when the real frame is shown: PaceMode with VRR; at a fixed refresh rate not 0 is
//                                                         framegen/slotPace.h, 0 the next vblank, for which the game's next flip waits.
//                                                         The longest a real frame waits: half the game's interval, and one refresh of the display
//                                                         with VRR, one vblank of the title's at a fixed rate. (There a flip comes at a vblank: with
//                                                         an uneven game it is up to one early or late against its place in the game's time.)
//                                                         Without frame generation, at a fixed rate with several refreshes a vblank: not 0 is
//                                                         presentation/earlyFrame.h, 0 each frame at its vblank
//   KYTY_FRAMEGEN_DRAW_AHEAD=0                            off (on by default since 2026-12-18)
//   KYTY_FRAMEGEN_PACE_LEAD=0                             the same, with VRR only
//   KYTY_FRAMEGEN_HOLD=0                                  the game is not held at half of what the display takes (framegen/gameHold.h): 2x pauses
//                                                         while the display has no refresh for a second picture. Nothing with KYTY_FRAMEGEN_PACE=0
//   KYTY_FRAMEGEN_PACE_LOG=<file>                         framegen/paceLog.h (diagnostic)
//   KYTY_FRAME_MARK=1                                     presentation/frameMarks.h (diagnostic): the same file, and without the switch above one beside this process's log
// All of them but KYTY_FRAMEGEN_HOLD began with KYTY_MAKO_FG_ while MAKO FG alone was paced. The former names still work where the new one is not set.
#pragma once
#include "graphics/picture/framegen/paceLog.h"
#include "graphics/picture/framegen/realFramePace.h"

#include <string>

namespace Picture::Control {

[[nodiscard]] bool DynamicClockSmooth(); // read once, and said once if it is not the usual one
[[nodiscard]] bool DynamicClockSmoothFrom(const char* value);
[[nodiscard]] bool DynamicEveryReal(); // likewise
[[nodiscard]] bool DynamicEveryRealFrom(const char* value);

// The pacing as this process's environment has it. One log line when it is not the usual one, one when a former name is what counts.
[[nodiscard]] FrameGen::PaceSettings ReadPaceSettings();
[[nodiscard]] std::string            PaceLogFile(); // empty: none
[[nodiscard]] FrameGen::PaceLog&     ThePaceLog();  // which is that file: one for the process, and never freed, for several threads write into it
[[nodiscard]] bool                   FrameMarksAsked();
// Beside the log that this process writes its messages to: "<folder>/<name>.log" gives "<folder>/<name>.marks.txt". Empty: that is no file.
[[nodiscard]] std::string            MarksFileBeside(const std::string& log);

// The meaning alone, for any environment (as getenv; an empty variable is an unset one). `former`: gets the former names that count, with a space
// before each.
struct PaceVariables {
	FrameGen::PaceSettings settings;
	std::string            log_file, former;
	bool                   marks = false;
};
[[nodiscard]] PaceVariables PaceVariablesFrom(const char* (*env)(const char* name));

} // namespace Picture::Control
