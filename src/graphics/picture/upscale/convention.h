// What an upscaler is told once, when it is made, about the images it will get, and the camera of a frame in those terms.
#pragma once
#include <cstdint>

namespace Picture::Upscale {

// FidelityFX's creation flags (ffx_upscale.h of FFX API 2.4), which Kyty's helper takes for every network.
inline constexpr uint32_t kHdr          = 1;
inline constexpr uint32_t kInverted     = 8;   // depth is 1 at the near plane
inline constexpr uint32_t kInfinite     = 16;  // the far plane is infinitely far
inline constexpr uint32_t kAutoExposure = 32;
inline constexpr uint32_t kDynamic      = 64;  // the render size changes from frame to frame
inline constexpr uint32_t kPerceptual   = 256; // the colours are gamma-encoded

// `flags` for a scene that is ready for an SDR display: not HDR, exposed already. Of the networks only FSR 4 wants to be told that it is
// gamma-encoded (`tell_encoded`); the others take that for granted.
inline uint32_t DisplayFlags(uint32_t flags, bool tell_encoded) {
	return (flags & ~(kHdr | kAutoExposure | kPerceptual)) | (tell_encoded ? kPerceptual : 0u);
}

struct CameraPlanes {
	float near_plane = 0.1f;
	float far_plane  = 1e30f;
	float fov_y      = 1.0f;
	bool  infinite   = true;
};

// The planes as FidelityFX wants them in a frame's description: with inverted depth near and far change places, an infinite one is 1e30.
inline void ApplyCameraPlanes(const CameraPlanes& cam, uint32_t flags, float* out_near, float* out_far, float* out_fov) {
	const float far_plane = (flags & kInfinite) != 0 || cam.infinite ? 1e30f : cam.far_plane;
	const bool  inverted  = (flags & kInverted) != 0;
	*out_near             = inverted ? far_plane : cam.near_plane;
	*out_far              = inverted ? cam.near_plane : far_plane;
	*out_fov              = cam.fov_y;
}

} // namespace Picture::Upscale
