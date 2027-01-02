#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/xefgSwitches.h"
#include "graphics/picture/framegen/xefg/generator.h"
#include "graphics/presentation/window/frameGenGuides.h"
#include "graphics/presentation/window/frameGenMako.h"

#include <cstdio>

namespace Libs::Graphics::FrameGen {

std::unique_ptr<Driver> MakeXefgDriver(const DriverParts& parts) {
	auto settings      = Picture::Control::Xefg::ReadSettings();
	settings.own_queue = settings.own_queue && parts.scheduler.OwnQueue();
	std::fprintf(stderr, "[frame generation] XeFG goes to %s\n", settings.own_queue ? "Kyty's own queue" : "the graphics queue");
	return DriverOf(parts, Picture::FrameGen::Xefg::Make(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgUnusable, std::move(settings)));
}

} // namespace Libs::Graphics::FrameGen
