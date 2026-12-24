// Whether what a game's pass names is fit for a temporal upscaler: its jitter and motion scale, its images, its projection matrix, and
// whether a frame follows the last one. No GPU and no guest memory.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/convention.h"

namespace Picture::Adapters {

// Jitter within half a render pixel, and a motion scale that is one.
inline bool ValidOffsets(float x, float y, float mx, float my) {
	return std::isfinite(x) && std::isfinite(y) && std::fabs(x) <= 0.5f && std::fabs(y) <= 0.5f && std::isfinite(mx) && std::isfinite(my) &&
	       mx != 0 && my != 0;
}

// The guard for a path that leads to another value than the jitter. A jitter is a fraction of a render pixel; the bound is above all that
// were recorded on right paths (at most 0.50, and one frame of 1.11 that is not explained), a wrong one gave up to 1914. NaN fails.
inline constexpr float kJitterMaxPixels = 2.0f;
inline bool            JitterPlausible(float x, float y) {
	return std::fabs(x) <= kJitterMaxPixels && std::fabs(y) <= kJitterMaxPixels;
}

// One 2D colour image, its first level only, no slices, at least w x h.
inline bool SingleView(const Gpu::Texture& t, uint32_t w, uint32_t h) {
	return !t.IsNull() && t.Type() == Libs::Graphics::Prospero::ImageType::kColor2D && !t.BaseLevel() && !t.LastLevel() && !t.BaseArray5() &&
	       !t.Depth() && t.Width5() + 1u >= w && t.Height5() + 1u >= h;
}
inline bool SingleViewOf(const Gpu::Texture& t, Size size) { // exactly that size
	return SingleView(t, size.w, size.h) && t.Width5() + 1u == size.w && t.Height5() + 1u == size.h;
}

// The four images of a TAA pass that writes at its render size: each of that size and of its format, no two the same memory, depth read
// from R and motion from RG. Nothing above 4K, the largest output.
struct TaaFormats {
	uint32_t color = 0, depth = 0, motion = 0, output = 0;
};
inline bool ExactViews(const TaaFormats& formats, const Gpu::Texture& color, const Gpu::Texture& depth, const Gpu::Texture& motion,
                       const Gpu::Texture& output, Size render) {
	if (render.w < 32 || render.h < 18 || render.w > 3840 || render.h > 2160) return false;
	const Gpu::Texture* views[] = {&color, &depth, &motion, &output};
	const uint32_t      wanted[] = {formats.color, formats.depth, formats.motion, formats.output};
	for (unsigned i = 0; i < 4; ++i) {
		if (!SingleViewOf(*views[i], render) || static_cast<uint32_t>(views[i]->Format()) != wanted[i]) return false;
		for (unsigned j = 0; j < i; ++j) {
			if (views[i]->Base40() == views[j]->Base40()) return false;
		}
	}
	return depth.DstSelX() == 4 && motion.DstSelX() == 4 && motion.DstSelY() == 5;
}

// A reactive mask beside those four: R8 at the render size, read from R, memory of its own.
inline bool ReactiveMaskView(const Gpu::Texture& mask, const Gpu::Texture& color, const Gpu::Texture& depth, const Gpu::Texture& motion,
                             const Gpu::Texture& output, Size render) {
	if (!SingleViewOf(mask, render) || static_cast<uint32_t>(mask.Format()) != 1u || mask.DstSelX() != 4) return false;
	const uint64_t base = mask.Base40();
	return base != color.Base40() && base != depth.Base40() && base != motion.Base40() && base != output.Base40();
}

// Near, far and vertical field of view from a right-handed perspective projection with reversed Z, column-major, 16 floats:
//   m[0] = cot(fov / 2) / aspect, m[5] = cot(fov / 2), m[11] = -1, m[15] = 0,
//   m[10] = near / (far - near), 0 if far is infinite; m[14] = near * far / (far - near), near if it is.
// False for anything else, another aspect than w : h, or planes no game has.
inline bool ExtractReversedZCamera(const float proj[16], uint32_t w, uint32_t h, Upscale::CameraPlanes* out) {
	if (proj == nullptr || out == nullptr || w < 32 || h < 18) return false;
	const float m00 = proj[0], m11 = proj[5], m22 = proj[10], m23 = proj[11], m32 = proj[14], m33 = proj[15];
	for (const float m: {m00, m11, m22, m23, m32, m33}) {
		if (!std::isfinite(m)) return false;
	}
	if (std::fabs(m23 + 1.0f) > 1e-4f || std::fabs(m33) > 1e-4f) return false;
	if (m00 < 0.05f || m00 > 100.0f || m11 < 0.05f || m11 > 100.0f) return false;
	const float aspect = static_cast<float>(w) / static_cast<float>(h);
	if (std::fabs((m11 / m00) - aspect) / aspect > 0.05f) return false;
	if (m32 <= 1e-4f || m22 < -1e-6f || m22 >= 1.0f) return false;
	const float ratio      = std::max(0.0f, m22);
	const bool  infinite   = ratio <= 1e-7f;
	const float near_plane = m32 / (1.0f + ratio);
	const float far_plane  = infinite ? 1e30f : m32 / ratio;
	const float fov_y      = 2.0f * std::atan(1.0f / m11);
	if (!std::isfinite(near_plane) || !std::isfinite(far_plane) || !std::isfinite(fov_y)) return false;
	if (near_plane < 0.01f || near_plane > 50.0f || far_plane <= near_plane * 2.0f || fov_y < 0.05f || fov_y > 3.0f) return false;
	*out = {near_plane, far_plane, fov_y, infinite};
	return true;
}

// The last frame an upscaler got. Motion vectors lead to the frame before: when that one was missed, or came long ago, or had another size,
// the upscaler's history does not belong to the next frame.
struct History {
	uint64_t source = 0, owner = 0; // the game's own count of its frames; whose history it is (a render level, a context)
	uint32_t width = 0, height = 0;
	double   time = 0;

	[[nodiscard]] bool Reset(const History& next, bool requested) const {
		return requested || !source || next.source != source + 1 || owner != next.owner || width != next.width || height != next.height ||
		       next.time <= time || next.time - time > 0.1;
	}
	// The time since this frame in milliseconds; 1/60 s after a pause or at the start.
	[[nodiscard]] float FrameMs(double now) const {
		const double elapsed = now - time;
		return time > 0 && elapsed > 0.001 && elapsed < 0.1 ? static_cast<float>(elapsed * 1000) : 1000.0f / 60;
	}
};

} // namespace Picture::Adapters
