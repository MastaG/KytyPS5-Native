// From a frame that a pass or a packet of the game's asked for to the work in the game's commands: who takes it, whether its images fit, who writes the
// picture. The translator's thread, under g_mutex.
#pragma once

#include <memory>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

UpscalerImages RunsImages(); // (the running upscaler's)
Admission AskRun(const Snapshot& s, const AdmissionFacts& f);
Picture::FrameGen::Stage::Facts FgFacts(); // (a hook of the stage's)
bool InsertFrame(const std::shared_ptr<Snapshot>& s, bool compute_ring, bool reader, Boundary* out);

} // namespace NativeUpscaler
