#include "graphics/presentation/window/frameGenCommon.h"

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/cadenceSwitches.h"

#include <cstdio>
#include <utility>

namespace Libs::Graphics {

FrameGenCommon::FrameGenCommon(FrameGenHost presenter)
    : host(std::move(presenter)), generators(host.graphics, host.scheduler, host.frames), log(Picture::Control::PaceLogFile()) {}

void FrameGenCommon::PutUp(Presenter::Frame& frame) {
	if (host.main.frame != nullptr && host.main.frame != &frame) host.frames.Release(host.main.frame);
	host.main = {&frame, 0, false};
	host.present();
}

void FrameGenCommon::CountShown(bool generated) {
	if (generated) NativeUpscaler::FgWorked();
	const std::string text = counts.Shown(generated, Picture::MonoSec());
	if (!text.empty()) std::fputs(text.c_str(), stderr);
}

} // namespace Libs::Graphics
