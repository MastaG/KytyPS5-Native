// MAKO FG's environment switches, read once each, and what they mean. The generators (framegen/mako) get them as values.
//
//   KYTY_FRAMEGEN=mako | mako_dynamic   MAKO FG makes the generated frames (off by default); dynamic: at the dynamic cadence (G52)
//   KYTY_MAKO_FG_VARIANT ...            which MAKO FG: makoVariant.h
//   KYTY_MAKO_FG_PACE=0 | 1 | 2         PaceMode
// MAKO FG's own program:
//   KYTY_MAKO_FG_HOST=<path>            mako-fg-host; else the program the Decky plugin's Setup tab downloads (makoModel.h HostPath)
//   KYTY_MAKO_FG_PACKAGE=<directory>    its model (optional, else the program's own)
//   KYTY_MAKO_FG_MODE=quality | balanced (default) | performance | extra-performance
//                                       how often motion is searched: every 1st, 2nd, 3rd, 4th pair
//   KYTY_MAKO_FG_FLOW=25..100           motion-analysis resolution in %, default 80 up to 1440 lines and less above, as MAKO
//   KYTY_MAKO_FG_LATENCY=1              framegen/mako/latencyLog.h (diagnostic)
// Kyty's runtime for MAKO FG's model:
//   KYTY_MAKO_FG_PACKAGE, _HOST         where the model is: ModelFolder
//   KYTY_MAKO_FG_HUD_MASK=0             the HUD of a title with a picture without it is interpolated with the scene. On by default since
//                                       2026-12-18: PPSA38500, no measurable fps cost, n=3
//   KYTY_MAKO_FG_HUD_DIFF=<lo>,<hi>,<bit>   HudSettings lo and hi (default 1.5 and 3 steps of the format); the third is checked, not used
//   KYTY_MAKO_FG_DUMP=<directory>       raw dumps, framegen/mako/dump.h (diagnostic); with it:
//     _DUMP_AT=<seconds>,...            when (default 90); _DUMP_FRAMES=1..12: how many generations each time (default 3)
//     _DUMP_TRIGGER=<file>              a dump is due when that file exists (it is deleted), in place of the seconds; looked for once a
//                                       real frame. For lining dumps up with scripted input
//   KYTY_MAKO_FG_HOLDOUT=1              each dump is a held-out frame
#pragma once
#include "graphics/picture/framegen/mako/settings.h"

#include <string>

namespace Picture::Control::Mako {

// MAKO FG was chosen for this start. Device creation asks for VK_KHR_external_semaphore_fd only then. Usable during static initialisation.
[[nodiscard]] bool Selected();
[[nodiscard]] bool DynamicSelected(); // ... at the dynamic cadence
// Kyty's runtime makes the frames now, not MAKO FG's own program (the variant row changes it during play). Kyty's is the default since
// 2026-12-18 (PPSA38500: 46.70 against 46.53 fps with the program, whose 327-356 MB RSS it saves; n=3+3). Without the model files it fails
// at its start with a line naming both ways to them, and MAKO FG stays off: no fallback to the program.
[[nodiscard]] bool LocalSelected();

// 0: as FSR 3's 2x, the real frame waits for the next tick (with VRR: the next flip, just before the next generated frame, so it stays one
// refresh and the generated one the rest). With VRR else, the real frame is shown at its own time after the generated one went ahead of
// it, between flips: 1, half an interval after the generated frame is done; 2 (default), the midpoint between it and the next generated
// frame's predicted time.
[[nodiscard]] int  PaceMode();
[[nodiscard]] bool Paced(); // not 0

// For a generator made now. Whose program it is, MakoModel::HostPath and HostPackage say: the caller fills those two in.
[[nodiscard]] Picture::FrameGen::Mako::ProgramSettings ReadProgramSettings();
[[nodiscard]] Picture::FrameGen::Mako::RuntimeSettings ReadRuntimeSettings();

// The meaning alone, for any environment (as getenv; an empty variable is an unset one).
using Environment = const char* (*)(const char* name);
[[nodiscard]] int                              PaceModeFrom(Environment env);
[[nodiscard]] Picture::FrameGen::Mako::ProgramSettings ProgramSettingsFrom(Environment env);
[[nodiscard]] Picture::FrameGen::Mako::HudSettings     HudSettingsFrom(Environment env);
[[nodiscard]] Picture::FrameGen::Mako::DumpSettings    DumpSettingsFrom(Environment env);
// The directory with transport.spv and weights.bin: KYTY_MAKO_FG_PACKAGE, else the model directory beside mako-fg-host, else the folder the
// Decky plugin downloads MAKO FG's model into when the user accepts its licence ($XDG_DATA_HOME or ~/.local/share, then
// KytyPS5-Native/mako-fg/model); without a model there, the one in MAKO FG's downloaded program beside it, which holds the same two files.
// Kyty never downloads it itself. Empty: nothing names one.
[[nodiscard]] std::string ModelFolder(Environment env, bool (*readable)(const std::string& path));

} // namespace Picture::Control::Mako
