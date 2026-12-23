// Reads at one go what a run's inputs will be read from, for a game whose streaming keeps the lock on guest memory taken: one or two attempts
// for a frame instead of one for each descriptor and number.
#pragma once
#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/taa/run.h"
#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Taa {

// The table that holds the TAA's colour (the other descriptors in the same one too), and the calibrated jitter with its block; `matrix`: the
// whole projection matrix around it. What cannot be read now is left to the reads themselves. `output`: the path of the image in use.
void ReadAhead(Gpu::Prefetch* ahead, const UserData&, const NativeUpscaler::Profiles::TitleProfile&, const Gpu::Path& output,
               const Calibration::Findings* found, bool matrix);

} // namespace Picture::Adapters::Taa
