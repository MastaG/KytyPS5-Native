#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <vector>

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// A headset at this machine, through the runtime of OpenXR's that is installed here: a source of headsets (headsetSource.h).
namespace Libs::Vr::OpenXr {

// Whether it may be looked for. KYTY_OPENXR=1: yes, 0: no. Without a word of it only for a player who gave --vr by hand and asked for no link to a headset
// elsewhere. Never by --vr-auto: the question loads the runtime's library into Kyty, and where SteamVR is the runtime
// that starts all of SteamVR, for a title that only happens to know VR.
[[nodiscard]] bool Asked();

// As headset.h: before the Vulkan instance; the extensions and the GPU; with the device; before it goes. False: no runtime or no headset here.
bool Find();
void Extensions(std::vector<const char*>& out, const std::vector<vk::ExtensionProperties>& available, bool device);
bool Gpu(vk::Instance instance, vk::PhysicalDevice& out);
bool Start(Graphics::GraphicContext& graphics); // false: there is none after all
void Stop();

} // namespace Libs::Vr::OpenXr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_
