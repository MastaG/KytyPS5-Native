// The driver of every generator with MAKO FG's interface (picture/framegen/mako/generator.h): MAKO FG's two, and LSFG.
#pragma once
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/window/frameGenDriver.h"

#include <memory>

namespace Libs::Graphics::FrameGen {

std::unique_ptr<Driver> DriverOf(const DriverParts& parts, std::unique_ptr<Picture::FrameGen::Mako::Generator> generator);

} // namespace Libs::Graphics::FrameGen
