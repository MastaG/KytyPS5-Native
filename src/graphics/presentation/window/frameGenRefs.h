// The presenter's frames as MAKO FG's and HelixSR's generators take them.
#pragma once
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/window/frameGenDriver.h"

namespace Libs::Graphics::FrameGen {

[[nodiscard]] inline Picture::FrameGen::Mako::FrameRef Real(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, f.fg_boundary, nullptr, f.mark.area};
}
[[nodiscard]] inline Picture::FrameGen::Mako::FrameRef Output(const Presenter::Frame& f) {
	return {f.view, ExtentOf(f), f.IsHdr(), f.IsLinear(), f.image.format, 0, f.image.image};
}

} // namespace Libs::Graphics::FrameGen
