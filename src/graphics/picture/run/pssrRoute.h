// The game's PSSR packets as the way to the upscaler, and their plain scaling where it does not take them.
#pragma once

#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

Pssr::Mode PssrMode();
bool PssrSession(); // (the game's PSSR packets are its way to the upscaler)
bool PssrFrameGen(); // (frame generation by a generator that works on that route)

} // namespace NativeUpscaler
