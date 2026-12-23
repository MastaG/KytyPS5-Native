// The motion of every pixel for an upscaler, from a TAA whose motion image holds only that of moving objects.
//
// "ue4_velocity_depth_v1", Unreal Engine 4's TAA: its velocity image is written, encoded, where an object moved (x > 0 says so); everywhere
// else a pixel moved because the camera did, which the TAA works out from that pixel's depth and the view's matrix from this frame's clip
// space to the last one's. An upscaler wants a complete image. mv_ue4.s writes one, of the velocity's size, in place of a plain copy:
//
//   screen = ((x + 0.5) / w * 2 - 1, 1 - (y + 0.5) / h * 2)
//   v.x > 0:  mv = v * velocity_scale + velocity_bias
//   else:     p  = [screen.x, screen.y, depth, 1] * ClipToPrevClip             (a row vector times a row-major matrix)
//             mv = screen - p.xy / p.w
//   output    = (mv.x * 0.5, -mv.y * 0.5)                                       (UV, y down, current minus previous)
//
// The program reads the matrix from the game's own constant buffer, so it is the one the game's TAA reads at that point of the commands.
#pragma once
#include <cstdint>
#include <cstring>

namespace Picture::Gpu::MotionReconstruct {

inline constexpr uint32_t kTableBytes = 128;
inline constexpr uint32_t kVgprs      = 16;

struct Params {
	uint32_t           matrix_off     = 0; // the matrix, 16 floats, in the view's constant buffer
	float              velocity_scale = 0; // the engine's encoding: 1 / (0.499 * 0.5) = 4.008016
	float              velocity_bias  = 0; // -(32767 / 65535) / (0.499 * 0.5) = -2.003975
	[[nodiscard]] bool Valid() const { // (the matrix lies where one s_buffer_load reaches: the first 64 KiB)
		return velocity_scale > 0.0f && velocity_scale < 1e4f && velocity_bias > -1e4f && velocity_bias < 1e4f && matrix_off % 4u == 0 &&
		       matrix_off + 64u <= 0x10000u;
	}
};

// The program's table: the T# of the velocity image, of the image to write and of the depth, the V# of the view's constant buffer, Params.
inline void WriteTable(uint8_t* table, const uint32_t velocity[8], const uint32_t motion[8], const uint32_t depth[8], const uint32_t view[4],
                       const Params& p) {
	uint32_t words[kTableBytes / 4] {};
	std::memcpy(words, velocity, 32);
	std::memcpy(words + 8, motion, 32);
	std::memcpy(words + 16, depth, 32);
	std::memcpy(words + 24, view, 16);
	std::memcpy(words + 28, &p, 12);
	static_assert(sizeof(Params) == 12);
	auto* out = reinterpret_cast<volatile uint32_t*>(table); // (write-combined memory: whole dwords)
	for (const uint32_t word: words) *out++ = word;
}

// What mv_ue4.s computes for one pixel, for the tests.
inline void Ue4Motion(const float m[16], const Params& p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, float depth, float vx, float vy,
                      float out_uv[2]) {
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

} // namespace Picture::Gpu::MotionReconstruct
