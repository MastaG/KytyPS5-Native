// Kyty's own FSR 3.1 upscaler: FidelityFX's (3rdparty/fidelityfx, the SDK frame generation uses) as a server in this process, without Wine.
// It speaks the messages of the HLX helper (upscale/wire.h), so the frame's way to it and back is the helper's: the shared images, which RADV
// exports as DMA-BUFs, are mapped for the game's rings by upscale/sharedImages, and the game waits at the same gate.
//
// It has a VkInstance and a VkDevice of its own, not the presenter's: a queue of its own (one without graphics, unless Settings asks
// for the other) and nothing shared with the presenter's submissions or lifetime.
// FidelityFX's few instance-level calls go through the presenter's loader (framegen/fsr3/ffxVulkanCalls.cpp), whose trampolines take any
// instance's physical device.
#pragma once
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/fsr31/settings.h"

namespace Picture::Upscale::Fsr31 {

// Serves one connection: makes its device when the layout arrives and its FSR 3.1 context at the first frame. Returns when Kyty has closed its
// end or a frame has failed, with all of it released. The log gets one line per event.
void Serve(OwnedFd socket, const Settings& settings);

} // namespace Picture::Upscale::Fsr31
