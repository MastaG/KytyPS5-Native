#pragma once
// PPSA38500 01.002.001 TAA route (on by default; KYTY_PPSA38500_TEMPORAL=0 off): the checks and conversions for the temporal inputs the
// composite route hands to HLX / FSR 3.1 (nativeUpscaler.cpp). Ported from dmorazasanchez's KytyPS5-Native-beta
// (68c0ce0f5 "validate the temporal guides on the base path", a195117ee "validate the reactive mask and extract live
// camera planes"); his PSSR route, crop capture and helper changes are not part of this port.
// Header-only and pure (no GPU, no guest memory), unit-tested in tests/NativeGpuTemporalInputsTests.cpp.

#include "graphics/shader/shaderBindings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace NativeUpscaler::Temporal {

// FidelityFX upscaler creation flags (ffx_upscale.h, FFX API 2.4): HDR, depth inverted, depth infinite, auto exposure,
// dynamic resolution, non-linear (perceptual) colour space.
constexpr uint32_t kHdr = 1, kInverted = 8, kInfinite = 16, kAutoExposure = 32, kDynamic = 64, kPerceptual = 256;

// The display-referred composite scene (gamma-encoded SDR): no HDR, no auto exposure, and for FidelityFX FSR 4 the
// perceptual-colour flag. PPSA38500's calibrated 0x79 becomes 0x158 for FSR 4 and 0x58 for the other backends.
inline uint32_t DisplayFlags(uint32_t flags, bool fsr) {
	return (flags & ~(kHdr | kAutoExposure | kPerceptual)) | (fsr ? kPerceptual : 0u);
}

// Jitter within half a render pixel and a non-zero motion vector scale.
inline bool ValidOffsets(float x, float y, float mx, float my) {
	return std::isfinite(x) && std::isfinite(y) && std::fabs(x) <= 0.5f && std::fabs(y) <= 0.5f && std::isfinite(mx) &&
	       std::isfinite(my) && mx != 0 && my != 0;
}

// A TAA jitter is a fraction of a render pixel; far beyond that, the profile's path reads something else (gaps.md G109). A guard
// against the wrong value, not a proof of the right one: the bound is above every value recorded on a correct profile (at most
// 0.50, and one frame of 1.11 that is not explained; a wrong path gave up to 1914). False for NaN.
constexpr float kJitterMaxPixels = 2.0f;
inline bool JitterPlausible(float x, float y) {
	return std::fabs(x) <= kJitterMaxPixels && std::fabs(y) <= kJitterMaxPixels;
}

using Texture = Libs::Graphics::ShaderTextureResource;
// One 2D colour image, mip 0 only, no array slices, at least w x h.
inline bool SingleView(const Texture& t, uint32_t w, uint32_t h) {
	return !t.IsNull() && t.Type() == Libs::Graphics::Prospero::ImageType::kColor2D && !t.BaseLevel() && !t.LastLevel() &&
	       !t.BaseArray5() && !t.Depth() && t.Width5() + 1u >= w && t.Height5() + 1u >= h;
}

// The TAA pass's colour (RGBA16F), depth (R32F), motion (RG16F) and output (RGBA16F) at exactly the render size (up to
// 3840x2160, the title's 4K output: the ultra_quality preset renders 2944x1656; David's port capped it at 2560x1440, the
// base-PS5 maximum), four distinct images, depth read from R and motion from RG. The composite route's own region checks
// still refuse a size HLX's regions do not hold.
inline bool Ppsa38500Views(const Texture& c, const Texture& d, const Texture& m, const Texture& o, uint32_t w, uint32_t h) {
	if (w < 32 || h < 18 || w > 3840 || h > 2160) return false;
	const Texture*     views[]   = {&c, &d, &m, &o};
	constexpr uint32_t formats[] = {71, 22, 29, 71};
	for (unsigned i = 0; i < 4; ++i) {
		const auto& t = *views[i];
		if (!SingleView(t, w, h) || t.Width5() + 1u != w || t.Height5() + 1u != h || static_cast<uint32_t>(t.Format()) != formats[i])
			return false;
		for (unsigned j = 0; j < i; ++j)
			if (t.Base40() == views[j]->Base40()) return false;
	}
	return d.DstSelX() == 4 && m.DstSelX() == 4 && m.DstSelY() == 5;
}

// PPSA38500's per-frame R8 reactive/particle mask (TAA table [2, 336]); David verified it from captured planes: 0 on opaque
// geometry, (0..0.9] on moving particles and leaves without motion vectors. R8 at the render size, read from R, distinct
// from the other four images.
inline bool Ppsa38500MaskView(const Texture& mask, const Texture& c, const Texture& d, const Texture& m, const Texture& o, uint32_t w,
                        uint32_t h) {
	if (!SingleView(mask, w, h) || mask.Width5() + 1u != w || mask.Height5() + 1u != h || static_cast<uint32_t>(mask.Format()) != 1u ||
	    mask.DstSelX() != 4)
		return false;
	const uint64_t base = mask.Base40();
	return base != 0 && base != c.Base40() && base != d.Base40() && base != m.Base40() && base != o.Base40();
}

struct CameraPlanes {
	float near_plane = 0.1f;
	float far_plane  = 1e30f;
	float fov_y      = 1.0f;
	bool  infinite   = true;
};

// Near/far planes and vertical FOV from a right-handed reversed-Z perspective projection, column-major (PPSA38500 TAA
// constant block [2, 656, 0], dwords 16..31, the block the calibrated jitter is read from):
//   m00 = proj[0] = cot(fovY/2) / aspect, m11 = proj[5] = cot(fovY/2),
//   m22 = proj[10] = near / (far - near) (0 if infinite), m23 = proj[11] = -1,
//   m32 = proj[14] = near * far / (far - near) (= near if infinite), m33 = proj[15] = 0.
// False for anything that is not such a matrix at this aspect ratio, or planes outside sane bounds.
inline bool ExtractReversedZCamera(const float proj[16], uint32_t w, uint32_t h, CameraPlanes* out) {
	if (proj == nullptr || out == nullptr || w < 32 || h < 18) return false;
	const float m00 = proj[0], m11 = proj[5], m22 = proj[10], m23 = proj[11], m32 = proj[14], m33 = proj[15];
	if (!std::isfinite(m00) || !std::isfinite(m11) || !std::isfinite(m22) || !std::isfinite(m23) || !std::isfinite(m32) ||
	    !std::isfinite(m33))
		return false;
	if (std::fabs(m23 + 1.0f) > 1e-4f || std::fabs(m33) > 1e-4f) return false;
	if (m00 < 0.05f || m00 > 100.0f || m11 < 0.05f || m11 > 100.0f) return false;
	const float aspect = static_cast<float>(w) / static_cast<float>(h);
	if (std::fabs((m11 / m00) - aspect) / aspect > 0.05f) return false;
	if (m32 <= 1e-4f || m22 < -1e-6f || m22 >= 1.0f) return false;
	const float m22_clamped = std::max(0.0f, m22);
	const float near_m      = m32 / (1.0f + m22_clamped);
	const bool  inf         = m22_clamped <= 1e-7f;
	const float far_m       = inf ? 1e30f : (m32 / m22_clamped);
	const float fov_y       = 2.0f * std::atan(1.0f / m11);
	if (!std::isfinite(near_m) || !std::isfinite(far_m) || !std::isfinite(fov_y)) return false;
	if (near_m < 0.01f || near_m > 50.0f || far_m <= near_m * 2.0f || fov_y < 0.05f || fov_y > 3.0f) return false;
	*out = {near_m, far_m, fov_y, inf};
	return true;
}

// The planes in FidelityFX's dispatch convention for the creation flags: inverted depth swaps near and far, an infinite
// far plane is 1e30.
inline void ApplyCameraPlanes(const CameraPlanes& cam, uint32_t flags, float* out_near, float* out_far, float* out_fov) {
	const bool inverted = (flags & kInverted) != 0;
	const bool infinite = (flags & kInfinite) != 0;
	if (inverted) {
		*out_near = (infinite || cam.infinite) ? 1e30f : cam.far_plane;
		*out_far  = cam.near_plane;
	} else {
		*out_near = cam.near_plane;
		*out_far  = (infinite || cam.infinite) ? 1e30f : cam.far_plane;
	}
	*out_fov = cam.fov_y;
}

// The frames handed to the upscaler: a missed TAA invocation breaks current -> previous reprojection even within 100 ms,
// so history restarts on a gap, a new owner (render level), a new size, a pause, or the caller's own reset.
struct History {
	uint64_t source = 0, owner = 0;
	uint32_t width = 0, height = 0;
	double   time = 0;

	[[nodiscard]] bool Reset(const History& next, bool requested) const {
		return requested || !source || next.source != source + 1 || owner != next.owner || width != next.width || height != next.height ||
		       next.time <= time || next.time - time > 0.1;
	}
	// The time since this frame in milliseconds, or 1/60 s after a pause or at the start (KYTY_NATIVE_PSSR=hlx-hdr).
	[[nodiscard]] float FrameMs(double now) const {
		const double elapsed = now - time;
		return time > 0 && elapsed > 0.001 && elapsed < 0.1 ? static_cast<float>(elapsed * 1000) : 1000.0f / 60;
	}
};

} // namespace NativeUpscaler::Temporal
