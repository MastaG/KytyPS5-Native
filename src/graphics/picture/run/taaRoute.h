// A game's own TAA as the way to the upscaler: its pass is found and read, and the frame goes to that dispatch, to the pass that converts its result, or
// to the last pass.
#pragma once

#include <cstdint>

#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

bool CompositeKeepsTaa();
bool CompositeRouteWanted(); // (the upscaler works at the game's last pass)
const Picture::Facts::ExactInputs* ExactInputsHere(); // (null: nothing is known, or the switch is off)
Taa::Adapter& TheTaa();
bool OutputsDecided(); // (where the TAA writes its result is known)
void DepthDonorScan(uint64_t shader, const uint32_t* ud, uint32_t have); // (a dispatch, which may show the depth image of a TAA that names none)
bool JitterRefused(); // (for so long that the player is told)

} // namespace NativeUpscaler
