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

// The game's depth (Front::depth_flags), as FidelityFX's contexts are made for it. The answer can become another while a game runs: a calibration
// ends, the first frame has told. Contexts for the new one cost the making of all images and the history, so it has to stand for some frames.
class DepthConvention {
public:
	// Once a frame. `made`: there are contexts for what this gave last.
	uint32_t Settled(uint32_t now, bool made) {
		if (!made || now == m_settled) {
			m_settled = now;
			m_stands  = 0;
		} else if (m_stands == 0 || now != m_next) {
			m_next   = now;
			m_stands = 1;
		} else if (++m_stands == kStands) {
			m_settled = now;
			m_stands  = 0;
		}
		return m_settled;
	}

	static constexpr int kStands = 30;

private:
	uint32_t m_settled = 0, m_next = 0;
	int      m_stands = 0; // frames in a row that said m_next
};

// Frames come that nothing can be generated from, though the generator itself works. The player is told once when that lasts, and once when it
// is over: a few such frames in a loading screen are no news, nor is a usual one between them. So "off" stays while a picture format that cannot be
// taken comes back more often than every kOver frames, though the frames between it get pictures: a notice that is late, not one that flickers.
class Interruption {
public:
	enum class Tell : uint8_t { Nothing, Off, Running };

	Tell Unusable(int worth_telling) { // one more frame; told from this many in a row on
		m_usable = 0;
		if (m_told || ++m_unusable < worth_telling) return Tell::Nothing;
		m_told = true;
		return Tell::Off;
	}
	Tell Usable() {
		m_unusable = 0;
		if (!m_told || ++m_usable < kOver) return Tell::Nothing;
		m_told = false;
		return Tell::Running;
	}
	void Running() { *this = {}; } // the player was told so for another reason

	static constexpr int kOver = 30;

private:
	int  m_unusable = 0, m_usable = 0;
	bool m_told = false;
};

} // namespace Picture::FrameGen::Fsr3
