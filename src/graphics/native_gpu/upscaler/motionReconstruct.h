#pragma once
// Motion vectors for upscalers from a TAA whose own motion input is not a complete motion field.
//
// "ue4_velocity_depth_v1" (Unreal Engine 4's TAA, e.g. PPSA10112's 9c85f2e377385df2): the velocity
// image holds motion only where a moving object wrote it, encoded (x > 0 means written); every other pixel's motion is
// the camera's, which the title's TAA reconstructs from that pixel's device depth and the view's ClipToPrevClip matrix.
// Upscalers (FSR, HLX) need the full field, so a compute pass (mv_ue4.s) writes it into the upscaler's motion input
// in place of the plain copy: UV units, current minus previous, at the velocity's own size.
//
// Per pixel (x, y) of a w x h image, as the title's TAA computes it (its ISA, lines ~100-124 of the 2026-12-18 disassembly):
//   screen = ((x + 0.5) / w * 2 - 1, 1 - (y + 0.5) / h * 2)                   (NDC, y up)
//   v.x > 0:  mv = v * velocity_scale + velocity_bias                          (DecodeVelocityFromTexture)
//   else:     p  = [screen.x, screen.y, depth, 1] * ClipToPrevClip             (row vector times a row-major 4x4)
//             mv = screen - p.xy / p.w
//   output    = (mv.x * 0.5, -mv.y * 0.5)                                       (UV, y down, current minus previous)
//
// Off unless a title profile names it (taa.motion_vectors "ue4_velocity_depth_v1" with taa.motion_reconstruction).
// No image of its own: it writes the upscaler's motion region, which is RG16F for such a profile (32 MiB at 4K, the
// same region the plain copy writes; for an RG32F velocity image it is half the size a copy would need).
// The ClipToPrevClip matrix is read by the shader from the title's own constant buffer (the view V#, copied into the
// table at the TAA's dispatch), so it is the matrix the title's TAA reads at that point of the command stream.
#include <cstdint>
#include <cstring>

namespace NativeUpscaler::MotionReconstruct {

// The pass's descriptor table (128 bytes): velocity T# (read), motion T# (written, the upscaler's region), depth T#
// (read), view V# (the title's constant buffer), then the constants the shader takes.
constexpr uint32_t kTableBytes    = 128;
constexpr uint32_t kVelocityOff   = 0;
constexpr uint32_t kMotionOff     = 32;
constexpr uint32_t kDepthOff      = 64;
constexpr uint32_t kViewOff       = 96;
constexpr uint32_t kMatrixOffOff  = 112; // u32: byte offset of ClipToPrevClip in the view buffer
constexpr uint32_t kScaleOff      = 116; // f32: velocity_scale
constexpr uint32_t kBiasOff       = 120; // f32: velocity_bias
constexpr uint32_t kVgprs         = 16;  // mv_ue4.s uses v0-v15

struct Params {
	uint32_t matrix_off = 0;     // ClipToPrevClip, 16 floats, in the view buffer
	float    velocity_scale = 0; // DecodeVelocityFromTexture: 1 / (0.499 * 0.5) = 4.008016
	float    velocity_bias  = 0; // -(32767 / 65535) / (0.499 * 0.5) = -2.003975
	[[nodiscard]] bool Valid() const {
		// (the matrix must lie inside the buffer's first 64 KiB, the s_buffer_load offset the shader uses)
		return velocity_scale > 0.0f && velocity_scale < 1e4f && velocity_bias > -1e4f && velocity_bias < 1e4f &&
		       matrix_off % 4u == 0 && matrix_off + 64u <= 0x10000u;
	}
};

inline void WriteTable(uint8_t* table, const uint32_t velocity[8], const uint32_t motion[8], const uint32_t depth[8],
                       const uint32_t view[4], const Params& p) {
	auto put = [&](uint32_t off, const void* src, size_t n) {
		volatile uint8_t* d = table + off;
		const auto*       s = static_cast<const uint8_t*>(src);
		for (size_t i = 0; i < n; i++) d[i] = s[i];
	};
	put(kVelocityOff, velocity, 32);
	put(kMotionOff, motion, 32);
	put(kDepthOff, depth, 32);
	put(kViewOff, view, 16);
	put(kMatrixOffOff, &p.matrix_off, 4);
	put(kScaleOff, &p.velocity_scale, 4);
	put(kBiasOff, &p.velocity_bias, 4);
	const uint32_t zero = 0;
	put(kBiasOff + 4u, &zero, 4);
}

// The shader's arithmetic on the CPU (the unit test's reference, and what mv_ue4.s computes per pixel).
inline void Ue4Motion(const float m[16], const Params& p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, float depth, float vx,
                      float vy, float out_uv[2]) {
	const float sx = (static_cast<float>(x) + 0.5f) * (1.0f / static_cast<float>(w)) * 2.0f - 1.0f;
	const float sy = 1.0f - (static_cast<float>(y) + 0.5f) * (1.0f / static_cast<float>(h)) * 2.0f;
	float       mx = 0, my = 0;
	if (vx > 0.0f) {
		mx = vx * p.velocity_scale + p.velocity_bias;
		my = vy * p.velocity_scale + p.velocity_bias;
	} else {
		const float px = m[0] * sx + m[4] * sy + m[8] * depth + m[12];
		const float py = m[1] * sx + m[5] * sy + m[9] * depth + m[13];
		const float pw = m[3] * sx + m[7] * sy + m[11] * depth + m[15];
		const float r  = 1.0f / pw;
		mx             = sx - px * r;
		my             = sy - py * r;
	}
	out_uv[0] = mx * 0.5f;
	out_uv[1] = my * -0.5f;
}

} // namespace NativeUpscaler::MotionReconstruct
