#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <memory>
#include <vector>

namespace Libs::Graphics {
struct GraphicContext;
struct VulkanImage;
class CommandBuffer;
} // namespace Libs::Graphics

// Output to a real headset through OpenXR. Everything here is inert unless a headset is allowed (--vr) and an OpenXR
// runtime with a headset is available; KYTY_OPENXR=0 turns it off. KYTY_VR_LINK=1 (or a port) takes the headset of an app
// on another machine in its place (headsetLink.h). A game's "VR headset" setting (menuVr.h, the Decky plugin; without one
// whether it supports VR, --vr-auto) and the system's "KytyLink" have the run script pass both. docs/VR.md has the switches.
namespace Libs::Vr {

// Creates the OpenXR instance. Call before the Vulkan instance exists, because the runtime names
// the Vulkan extensions and the GPU it needs.
void OpenXrInit();

// Appends the Vulkan instance or device extensions the runtime needs, when available.
void OpenXrAppendExtensions(std::vector<const char*>&                   out,
                            const std::vector<vk::ExtensionProperties>& available, bool device);

// The physical device the runtime renders with. False when OpenXR is not in use.
bool OpenXrPhysicalDevice(vk::Instance instance, vk::PhysicalDevice& out);

// Creates the session and starts the headset thread. Call once the device and queue exist.
void OpenXrStartSession(Graphics::GraphicContext& graphics);

// Stops the headset thread and destroys the session. Call before the device is destroyed.
void OpenXrShutdown();

// The size of an eye's picture the headset asks for; zero without a headset.
[[nodiscard]] vk::Extent2D OpenXrEyeSize();

// Render thread, headset flips only: scales the picture into a staging image for the headset thread. It holds both
// eyes side by side, or (`flat`) one picture for both, which hangs in front of the head (headsetLayout.h). The source
// is in transfer-source layout.
void OpenXrQueueEyeSource(Graphics::CommandBuffer& command, const Graphics::VulkanImage& source, bool flat);
// The same for a headset flip that shows nothing.
void OpenXrQueueBlack(Graphics::CommandBuffer& command);

// Present thread: where Kyty's overlay goes for the headset too. Null while no app is connected or the player's switch is
// off, and with KYTY_VR_OVERLAY=0, which also keeps the headset's controllers out of Kyty's menu.
class HeadsetOverlay;
[[nodiscard]] std::shared_ptr<HeadsetOverlay> OpenXrOverlay();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OPENXRHEADSET_H_
