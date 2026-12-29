// For a build without KytyLink's library (CMakeLists.txt, KYTY_KYTYLINK). When it is asked for, the log and the menu say that it is not there.
#include "common/logging/log.h"
#include "graphics/presentation/frameMarks.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/linkFigures.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/link/settings.h"

#include <cstdio>
#include <cstdlib>

namespace Libs::Graphics::FrameMarks {

bool On() {
	static const bool told = [] {
		const char* v = std::getenv("KYTY_FRAME_MARK");
		if (v != nullptr && v[0] == '1') std::fprintf(stderr, "[frame marks] KYTY_FRAME_MARK=1: not in this build of Kyty, which was made without KytyLink\n");
		return false;
	}();
	return told;
}
PictureMark OfTitle(vk::Extent2D) { return {}; }
void Draw(vk::CommandBuffer, vk::ImageView, vk::Rect2D, uint32_t, const PictureMark&, Part) {}

} // namespace Libs::Graphics::FrameMarks

namespace Libs::Link {

bool On() { return false; }
void Start(Graphics::GraphicContext&) {
	if (Asked().on) {
		Log::WriteToConsoleAndLog("KytyLink: not running: it was asked for, and this build of Kyty was made without it\n");
	}
}
void Stop() {}
bool StopWithin(int, bool) { return true; }
Vr::LinkStatus Status() { return Asked().on ? Vr::LinkStatus {Vr::LinkStatus::Kind::NotRunning, "Not in this build"} : Vr::LinkStatus {}; }
void Screen(Graphics::CommandBuffer&, Graphics::CommandScheduler&, Graphics::Presenter::Frame&, const Graphics::Presenter::Layer&, Comes) {}
void Shown(uint64_t) {}
bool TakesScreen() { return false; }
bool AsksForScreen() { return false; }
std::vector<LinkedDevice> LinkedDevices() { return {}; }
void Unpair(const std::string&) {}
NewDevices GetNewDevices() { return {}; }
void LetAsk(bool) {}
void TurnAway() {}
std::shared_ptr<Vr::HeadsetOverlay> Overlay() { return nullptr; }
std::optional<Figures> GetFigures() { return std::nullopt; }

} // namespace Libs::Link
