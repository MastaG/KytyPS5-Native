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
// title: an app is shown the finished picture, or both eyes when the title is in VR and the app has a headset (for which KytyLink is one source among others,
// presentation/headsetSource.h), with the sound and Kyty's menu. Off unless
// KYTY_KYTYLINK=1 (settings.h has the switches); then three threads wait (host.h), and all else is there only while an app is. docs/KYTYLINK.md.
// A build without the library has these functions, too, and they do nothing (linkOff.cpp).
namespace Libs::Link {

// KytyLink was asked for, and this build has it. Does not change while the title runs.
[[nodiscard]] bool On();

// Once the device is there; and before it goes, with the threads that draw at an end.
void Start(Graphics::GraphicContext& graphics);
void Stop();
// How the title ends, as far as Kyty knows it. An app says nothing about Quit, so that is only for what the player did: in Kyty's menu, or in the title's own (titleExit.h).
enum class Ends : uint8_t {
	NotKnown,
	GoesOn, // with its next program, or once more
	Quit,
	Outside, // a signal, or its window was closed
	Failed
};
// The same where the process ends or becomes the title's next program and no destructor runs. The app hears that the title has ended, or that it goes on: then it
// looks for it again for half a minute. KytyLink's service hears how. It takes so long at the most, for some of it waits for the GPU. False: it was not done by then, and goes on while the caller
// leaves, which then must not destroy anything (no exit).
bool StopWithin(int ms, Ends how);
inline constexpr int LEAVE_MS = 1500;

[[nodiscard]] Vr::LinkStatus Status(); // for the menu

// Present thread or GPU thread, while a frame of the main port is drawn for the TV: the same for the app, by commands of `scheduler`.
// Once: a frame of the title's, taken if it is newer than the last one that was. Next and Later with frame generation, where the numbers of the frames do not tell
// their order: each is taken once, in the order in which they come here. Later: it is drawn before its time and goes to the app when Shown says so.
enum class Comes : uint8_t { Once, Next, Later };
void Screen(Graphics::CommandBuffer& command, Graphics::CommandScheduler& scheduler, Graphics::Presenter::Frame& main, const Graphics::Presenter::Layer& over, Comes how = Comes::Once);
// The frame with this Frame::serial has gone to the display, `at` (Picture::MonoSec): when its picture is due at the app.
void Shown(uint64_t serial, double at);
// An app gets its pictures there: a flip that goes to the display directly would miss it.
[[nodiscard]] bool TakesScreen();
// And it needs no draws for that, so Screen can record into a compute queue's commands, for a picture with nothing laid over it and without effects.
[[nodiscard]] bool TakesByPass();
// What became of the TV's pictures that came here for an app, since the start: made by the compute pass, drawn, or neither, because the commands were for a queue that does not draw and the pass
// could not do it either. One that the app did not want is in none of them. Any thread.
struct ScreenWays {
	uint64_t by_pass = 0, drawn = 0, refused = 0;
};
[[nodiscard]] ScreenWays GetScreenWays();
// It has not got the last one: it is to be drawn once more.
[[nodiscard]] bool AsksForScreen();


// Present thread: where Kyty's overlay goes, too; null: nowhere.
[[nodiscard]] std::shared_ptr<Vr::HeadsetOverlay> Overlay();

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINK_H_
