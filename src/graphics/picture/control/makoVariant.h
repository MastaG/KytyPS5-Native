// Which MAKO FG runs (the "MAKO FG variant" row; MAKO FG by Eugenio Segala):
//   flow     Kyty's runtime (framegen/mako/runtime.cpp) on FSR 3 optical flow measured between the frames (the default)
//   game     Kyty's runtime on the title's motion vectors
//   program  MAKO FG's own program, mako-fg-host (framegen/mako/program.cpp)
// KYTY_MAKO_FG_VARIANT=flow | game | program. Without it the two older switches still decide, so env files and test scripts keep working:
// KYTY_MAKO_FG_RUNTIME=kyty | host (unset: host when KYTY_MAKO_FG_HOST is set, else kyty) and, with Kyty's runtime,
// KYTY_MAKO_FG_MOTION=flow | game (unset: flow).
#pragma once
#include <atomic>
#include <cstdint>

namespace Picture::Control::MakoVariant {

enum class Kind : uint8_t { Flow, Game, Program };

// The meaning of the switches alone; null or empty: not set.
Kind        From(const char* variant, const char* runtime, const char* motion, bool host_named);
const char* Value(Kind kind); // as KYTY_MAKO_FG_VARIANT and the menu file name it

Kind FromEnv(); // what this start asked for
// Optical flow was asked for by name, it is not merely the default: where it cannot run that is then said.
bool FlowNamed();

// The one that runs now. Any thread. The menu's row changes it during play and so counts Epoch() up. Another epoch is another choice for frame
// generation's stage (framegen/stage.h): the old generator (Kyty's runtime, or the program and its shared images) is freed first, as when FSR 3
// and MAKO FG swap.
Kind                         Current();
void                         SetCurrent(Kind kind);
const std::atomic<uint32_t>& Epoch();

} // namespace Picture::Control::MakoVariant
