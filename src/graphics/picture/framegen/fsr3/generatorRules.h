// The generator's decisions that are arithmetic alone (tests/picture/fsr3GeneratorTests.cpp).
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/fsr3/settings.h"
#include "graphics/picture/framegen/guideFrame.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Picture::FrameGen::Fsr3 {

// FfxFrameInterpolationDispatchDescription::kytyLocal: the strength and the three switches in one number (2, 4 and 8 on top of it), then the
// range.
inline std::array<float, 3> Fallbacks(const Settings& s) {
	return {s.local_strength + (s.edge ? 2.0f : 0.0f) + (s.occluder ? 4.0f : 0.0f) + (s.steady ? 8.0f : 0.0f), s.local_low, s.local_high};
}

// The picture optical flow looks at.
constexpr Size FlowSize(Size frame, uint32_t divisor) {
	return {std::max(frame.w / divisor, 1u), std::max(frame.h / divisor, 1u)};
}

// Whether a frame of this height is generated at a smaller one, and at which size then (the frame's shape kept).
constexpr bool IsShrunk(Size frame, uint32_t working_height) {
	return working_height != 0 && frame.h > working_height;
}
constexpr Size ShrunkSize(Size frame, uint32_t working_height) {
	return {static_cast<uint32_t>(static_cast<uint64_t>(frame.w) * working_height / frame.h), working_height};
}

// Kyty's own lower limit, not one of FidelityFX.
constexpr bool LargeEnough(Size frame) {
	return frame.w >= 64 && frame.h >= 64;
}

// A set of guides the interpolation can use: both planes of one size, and numbers that are some. (A frame whose upscaling was not Kyty's can
// come with planes of 0x0 and, divided by that, NaN for its jitter and motion scale.)
inline bool GuidesUsable(const GuideFrame& f) {
	const bool planes = f.depth.width != 0 && f.depth.height != 0 && f.depth.width == f.motion.width && f.depth.height == f.motion.height;
	const bool motion = std::isfinite(f.jitter[0]) && std::isfinite(f.jitter[1]) && std::isfinite(f.mv_scale[0]) && std::isfinite(f.mv_scale[1]);
	return planes && motion && std::isfinite(f.fov_y) && f.fov_y > 0.0f && std::isfinite(f.frame_ms) && f.frame_ms > 0.0f;
}

} // namespace Picture::FrameGen::Fsr3
