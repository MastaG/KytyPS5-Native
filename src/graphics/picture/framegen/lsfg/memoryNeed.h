// What LSFG will take of the memory, before it is started: for whoever decides whether it fits. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/lsfg/settings.h"

namespace Picture::FrameGen::Lsfg {

// The images it shares with Kyty: two real frames and the generated one.
uint64_t SharedBytes(Size frame);
// With what the model takes for itself, which it does not say before.
uint64_t BytesFor(const Settings& settings, Size frame);

} // namespace Picture::FrameGen::Lsfg
