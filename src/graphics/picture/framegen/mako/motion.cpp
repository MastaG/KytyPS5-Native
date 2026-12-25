#include "graphics/picture/framegen/mako/motion.h"

#include <algorithm>

namespace Picture::FrameGen::Mako {

FlowConstants TitleMotion(GuidePlane motion, GuidePlane depth, Size size, const float (&scale)[2], int frames, bool depth_inverted) {
	FlowConstants f {};
	f.motion_offset   = static_cast<uint32_t>(motion.offset / 4);
	f.motion_pitch    = motion.pitch;
	f.depth_offset    = static_cast<uint32_t>(depth.offset / 4);
	f.depth_pitch     = depth.pitch;
	f.size[0]         = static_cast<int32_t>(size.w);
	f.size[1]         = static_cast<int32_t>(size.h);
	f.motion_scale[0] = scale[0] * static_cast<float>(frames);
	f.motion_scale[1] = scale[1] * static_cast<float>(frames);
	f.t               = 0.5f;
	f.depth_inverted  = depth_inverted ? 1u : 0u;
	return f;
}

Size MeasuredSize(Size frame) {
	return {std::max(frame.w / 2, 1u), std::max(frame.h / 2, 1u)};
}

Size VectorGrid(Size measured) {
	return {(measured.w + 7) / 8, (measured.h + 7) / 8};
}

void UseMeasuredMotion(FlowConstants* flow, Size measured, Size grid) {
	const Size size {static_cast<uint32_t>(flow->size[0]), static_cast<uint32_t>(flow->size[1])};
	flow->of_size[0]  = static_cast<int32_t>(grid.w);
	flow->of_size[1]  = static_cast<int32_t>(grid.h);
	flow->of_scale[0] = static_cast<float>(grid.w) / static_cast<float>(size.w);
	flow->of_scale[1] = static_cast<float>(grid.h) / static_cast<float>(size.h);
	flow->of_px[0]    = static_cast<float>(size.w) / static_cast<float>(measured.w);
	flow->of_px[1]    = static_cast<float>(size.h) / static_cast<float>(measured.h);
	flow->of_offset   = static_cast<uint32_t>(TensorWords(size));
	flow->of_on       = 1;
}

} // namespace Picture::FrameGen::Mako
