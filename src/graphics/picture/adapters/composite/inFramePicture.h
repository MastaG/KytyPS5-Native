// A frame at the game's last pass as the picture that an upscaler in the game's own frame is asked for (upscale/inFrame.h).
//
// The colours are read where the last pass would read them: exposed, graded and, in HDR, linear. Depth and motion are Kyty's copies from the game's TAA
// (handover.h). There is no exposure image and no mask: the game's own mask says something else than the one of PSSR.
#pragma once
#include <algorithm>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/inFrame.h"

namespace Picture::Adapters::Composite {

// `flags`: what an upscaler for this last pass is told of its images (Upscaler::Flags).
inline Upscale::InFramePicture PictureOf(const CapturedFrame& s, uint32_t flags) {
	Upscale::InFramePicture p;
	const auto              image = [&s](unsigned role) {
        Upscale::InFramePicture::Image to;
        std::ranges::copy(s.res[role].t.fields, to.begin());
        return to;
	};
	p.output         = image(kOutput);
	p.color          = image(kColor);
	p.motion         = image(kMotion);
	p.depth          = image(kDepth);
	p.render         = s.n.render;
	p.jitter         = {s.n.jitter[0], s.n.jitter[1]};
	p.motion_scale   = {s.n.motion_scale[0], s.n.motion_scale[1]};
	p.near_plane     = std::min(s.n.near_plane, s.n.far_plane); // (they change places with reversed depth: Upscale::ApplyCameraPlanes)
	p.far_plane      = std::max(s.n.near_plane, s.n.far_plane);
	p.reversed_depth = (flags & Upscale::kInverted) != 0;
	p.auto_exposure  = (flags & Upscale::kAutoExposure) != 0;
	return p;
}

} // namespace Picture::Adapters::Composite
