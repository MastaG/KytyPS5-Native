#include "graphics/presentation/window/frameGenCommon.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/cadenceSwitches.h"

#include <cstdio>
#include <utility>

namespace Libs::Graphics {

FrameGenCommon::FrameGenCommon(FrameGenHost presenter)
    : host(std::move(presenter)), generators(host.graphics, host.scheduler, host.frames), log(Picture::Control::ThePaceLog()) {}

void FrameGenCommon::PutUp(Presenter::Frame& frame) {
	if (frame.coming != 0) (void)Bring(true);
	if (host.main.frame != nullptr && host.main.frame != &frame) Release(host.main.frame);
	host.main = {&frame, 0, false};
	host.present();
}

void FrameGenCommon::Release(Presenter::Frame* frame) {
	if (frame->coming != 0) generators.Get()->Forget(*frame); // (its generator is there: one that goes brings its picture first)
	host.frames.Release(frame);
}

bool FrameGenCommon::Bring(bool wait) {
	auto* const driver = generators.Get();
	return driver != nullptr && driver->Bring(wait);
}

bool FrameGenCommon::DrawAhead(Presenter::Frame& frame) {
	if (frame.coming != 0) return false;
	host.draw_ahead(frame);
	return true;
}

bool FrameGenCommon::IsDone(const Made& made) {
	if (made.coming == 0) return host.scheduler.IsFree(made.tick);
	auto* const driver = generators.Get();
	return driver == nullptr || driver->IsMade(made.coming);
}

void FrameGenCommon::CountShown(bool generated) {
	if (generated) NativeUpscaler::FgWorked();
	const std::string text = counts.Shown(generated, Picture::MonoSec());
	if (!text.empty()) std::fputs(text.c_str(), stderr);
}

} // namespace Libs::Graphics
