#include "graphics/presentation/window/frameGenCommon.h"

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/cadenceSwitches.h"

#include <cstdio>
#include <utility>

namespace Libs::Graphics {

FrameGenCommon::FrameGenCommon(FrameGenHost presenter)
    : host(std::move(presenter)), generators(host.graphics, host.scheduler, host.frames), log(Picture::Control::ThePaceLog()) {}

void FrameGenCommon::PutUp(Presenter::Frame& frame) {
	if (host.main.frame != nullptr && host.main.frame != &frame) host.frames.Release(host.main.frame);
	host.main = {&frame, 0, false};
	host.present();
}

void FrameGenCommon::AwaitPicture(const Presenter::Frame& generated) {
	if (auto* const driver = generators.Get(); driver != nullptr) driver->AwaitPicture(generated.present_tick); // (one that has gone has waited for its pictures)
}

void FrameGenCommon::CountShown(bool generated) {
	if (generated) NativeUpscaler::FgWorked();
	const std::string text = counts.Shown(generated, Picture::MonoSec());
	if (!text.empty()) std::fputs(text.c_str(), stderr);
}

} // namespace Libs::Graphics
