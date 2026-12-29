// LSFG (picture/framegen/lsfg) as the presenter drives it: as MAKO FG's own program, whose interface it has.
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/lsfgSwitches.h"
#include "graphics/picture/framegen/lsfg/generator.h"
#include "graphics/presentation/window/frameGenGuides.h"
#include "graphics/presentation/window/frameGenMako.h"

namespace Libs::Graphics::FrameGen {

std::unique_ptr<Driver> MakeLsfgDriver(const DriverParts& parts) {
	return DriverOf(parts, Picture::FrameGen::Lsfg::Make(parts.graphics, parts.scheduler, parts.errands, kGuides, NativeUpscaler::FgUnusable,
	                                                     Picture::Control::Lsfg::ReadSettings()));
}

} // namespace Libs::Graphics::FrameGen
