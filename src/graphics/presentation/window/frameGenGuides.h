// The running game's guides, for every generator that reads them.
#pragma once
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/framegen/guideFrame.h"

namespace Libs::Graphics::FrameGen {

inline constexpr Picture::FrameGen::GuideSource kGuides {.take        = NativeUpscaler::FgTake,
                                                         .release     = NativeUpscaler::FgRelease,
                                                         .buffer_fd   = NativeUpscaler::FgBufferFd,
                                                         .depth_flags = NativeUpscaler::FgDepthFlags,
                                                         .has_hudless = NativeUpscaler::FgHasHudless};

} // namespace Libs::Graphics::FrameGen
