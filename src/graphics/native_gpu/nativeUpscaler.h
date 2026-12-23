// Everything the emulator asks of a game's run through graphics/picture/, under the name it had when it was one file beside the translator. New code includes
// the one header it needs:
//
//   run/record.h    the translator, while it translates or scans the game's commands
//   run/marks.h     the label tracker, at the GPU's end marks
//   run/present.h   VideoOut and the presenter
//   run/desk.h      the Home menu
//   run/start.h     the start of a game, and the game's own threads
//
// nativeUpscaler.cpp answers all five with the one run there is; nativeUpscalerOff.cpp in a build without the upscaler (KYTY_NATIVE_UPSCALER).
#pragma once

#include "graphics/picture/run/desk.h"
#include "graphics/picture/run/marks.h"
#include "graphics/picture/run/present.h"
#include "graphics/picture/run/record.h"
#include "graphics/picture/run/start.h"

#define KYTY_MAKO_DYNAMIC 1 // (the menu offers mako_dynamic only in a build that runs it: gameMenu.cpp)

namespace NativeUpscaler {
using namespace Picture::Run;
using FgPlane = Picture::FrameGen::GuidePlane; // (until framegen/ calls it by its name)
} // namespace NativeUpscaler
