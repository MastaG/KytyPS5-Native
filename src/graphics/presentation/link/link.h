#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINK_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINK_H_

#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/presenter.h"

#include <cstdint>
#include <memory>

namespace Libs::Graphics {
class CommandScheduler;
struct GraphicContext;
} // namespace Libs::Graphics

namespace Libs::Vr {
class HeadsetOverlay;
} // namespace Libs::Vr

// KytyLink: a running title on another device in the home network. Kyty is the host of the library's session (3rdparty/kytylink, session/hostSession.h) for every
// title: an app is shown the finished picture, or both eyes when the title is in VR and the app has a headset, with the sound and Kyty's menu. Off unless
// KYTY_KYTYLINK=1 (settings.h has the switches); then one thread of the library's listens, and all else is there only while an app is. docs/KYTYLINK.md.
// A build without the library has these functions, too, and they do nothing (linkOff.cpp).
namespace Libs::Link {

// KytyLink was asked for, and this build has it. Does not change while the title runs.
[[nodiscard]] bool On();

// Once the device is there; and before it goes, with the threads that draw at an end.
void Start(Graphics::GraphicContext& graphics);
void Stop();
// The same where the process ends or becomes the title's next program and no destructor runs. The app hears that the title has ended, or that it goes on: then it
// looks for it again for half a minute. It takes so long at the most, for some of it waits for the GPU. False: it was not done by then, and goes on while the caller
// leaves.
bool StopWithin(int ms, bool goes_on);
inline constexpr int LEAVE_MS = 1500;

[[nodiscard]] Vr::LinkStatus Status(); // for the menu

// Present thread or GPU thread, while a frame of the main port is drawn for the TV: the same for the app, by commands of `scheduler`.
void Screen(Graphics::CommandBuffer& command, Graphics::CommandScheduler& scheduler, Graphics::Presenter::Frame& main, const Graphics::Presenter::Layer& over);
// An app gets its pictures there: a flip that goes to the display directly would miss it.
[[nodiscard]] bool TakesScreen();
// It has not got the last one: it is to be drawn once more.
[[nodiscard]] bool AsksForScreen();

// GPU thread: a flip of the headset's port; `frame` null: black.
void Eyes(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat);
// The title has left the headset.
void NoEyes();
// The title's haptics changed (Vr::ControllersShake).
void Shaken();

// Present thread: where Kyty's overlay goes, too; null: nowhere.
[[nodiscard]] std::shared_ptr<Vr::HeadsetOverlay> Overlay();

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINK_H_
