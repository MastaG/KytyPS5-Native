// In-process FSR 3.1 upscaler for the native upscaler boundary (NativeUpscaler::UpscalerKind::Fsr3, BC-250 only).
//
// The vendored FidelityFX SDK's FSR 3.1 upscaler (3rdparty/fidelityfx, the same SDK frame generation uses) on a Vulkan
// device of Kyty's own, in this process: no Wine helper. It serves the same wire protocol as the HLX helper
// (picture/upscale/wire.h) over a socketpair, so the boundary, the CPU-held gate and the native copy shaders are the HLX
// path's, unchanged. Its six textures are exported from RADV as DMA-BUFs and mapped into the native GPU VM exactly as
// the helper's are (picture/upscale/sharedImages.h).
//
// Its own VkInstance and VkDevice, not the presenter's: a queue of its own (a compute queue by default,
// KYTY_FSR3_QUEUE=graphics for the universal one) and nothing shared with the presenter's submissions or lifetime.
// The FidelityFX backend's few instance-level calls go through the presenter's loader (ffxVulkanCalls.cpp's
// kyty_ffx_vk* routing), which the Vulkan loader's trampolines accept for any instance's physical device.
#pragma once

namespace NativeUpscaler::Fsr3 {

using LogFn = void (*)(const char* line);
// Starts the server thread. Returns Kyty's end of a SOCK_SEQPACKET socketpair (close-on-exec), or -1. The thread
// creates its device when the layout arrives and its FSR 3.1 context at the first frame, and ends (releasing all of
// it) when Kyty closes its end. `log` receives one JSON line per event (thread-safe callers only).
int Start(LogFn log);
// After Kyty closed its end: waits up to `timeout_s` for the thread to release its Vulkan objects. False: it has not
// ended (it is then detached and finishes on its own).
bool Join(double timeout_s);

} // namespace NativeUpscaler::Fsr3
