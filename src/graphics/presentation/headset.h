#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSET_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSET_H_

#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/presenter.h"

#include <memory>
#include <vector>

namespace Libs::Graphics {
struct GraphicContext;
class CommandBuffer;
} // namespace Libs::Graphics

// The title's headset, wherever it comes from (headsetSource.h), for the window, video out and the presenter. What titles and controllers ask of it: vrInput.h.
namespace Libs::Vr {

// Before the Vulkan instance exists, because a runtime on this machine names the extensions and the GPU that it needs. All of these do nothing in a start
// without a headset (Config::VrEnabled).
void HeadsetInit();
void HeadsetExtensions(std::vector<const char*>& out, const std::vector<vk::ExtensionProperties>& available, bool device);
bool HeadsetGpu(vk::Instance instance, vk::PhysicalDevice& out); // false: it does not matter
// Once the device and its queue exist, and before they go.
void HeadsetStart(Graphics::GraphicContext& graphics);
void HeadsetStop();

// The size of an eye's picture that the headset asks for; zero: whatever the title has.
[[nodiscard]] vk::Extent2D HeadsetEyeSize();
// GPU thread, a flip of the headset's port: `frame` in transfer-source layout, null: it shows nothing. `flat`: one picture for both eyes.
void ShowInHeadset(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat);

// Present thread: where Kyty's overlay goes, too: to the headset, or to an app of KytyLink's without one. Null: nowhere, as with KYTY_VR_OVERLAY=0, which also
// keeps the headset's controllers out of Kyty's menu.
class HeadsetOverlay;
[[nodiscard]] std::shared_ptr<HeadsetOverlay> OverlayElsewhere();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSET_H_
