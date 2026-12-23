// What frame generation takes from the game's frame: whether and with what it may run, the copies of depth and motion, the picture without HUD.
#pragma once

#include <cstdint>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

Guides::Choice FgChoice();
bool FgReadsGuides(const Guides::Choice& c);
Guides::Stage::Plan FgPlan(const Guides::Choice& choice, Picture::Size seen);
Guides::Stage::Facts FgFacts(); // (as the next two, a hook of the stage's)
void FgTell();
bool FgWanted();
Gpu::LateBuffer::Use FgImagesFor(const Snapshot& s);
void FgEmit(Snapshot& s, uint32_t slot, unsigned& table, bool compute_ring, std::vector<uint32_t>& ib);
void FgComplete(int k, bool reached);
bool HudCopyRefused(); // (HdrHud's copy got no memory)
void EmitHudless(const ShaderTextureResource& picture, uint64_t id, std::vector<uint32_t>& ib, bool encoded);

} // namespace NativeUpscaler
