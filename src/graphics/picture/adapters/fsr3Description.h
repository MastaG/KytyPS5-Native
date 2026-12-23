// The description a game hands to its own FSR 3 (FidelityFX 3.1's dispatch description as built for this console): where its numbers and
// images are. Read from verified dispatches; the live check compares every image with what the passes really bind.
#pragma once
#include <array>
#include <cstdint>
#include <cstring>

#include "graphics/picture/upscale/frame.h"

namespace Picture::Fsr3Description {

inline constexpr size_t kBytes = 0x730;
using Bytes                    = std::array<uint8_t, kBytes>;

// The images, by a pointer to each one's T#: colour, depth, motion, exposure, reactive, composition, output.
inline constexpr uint32_t kImages[] = {0x008, 0x0b8, 0x168, 0x218, 0x2c8, 0x378, 0x638};

inline Upscale::FrameNumbers Numbers(const Bytes& bytes) {
	const auto get = [&bytes](size_t at, auto& to) { std::memcpy(&to, bytes.data() + at, sizeof(to)); };
	Upscale::FrameNumbers n;
	get(0x6e8, n.jitter);
	get(0x6f0, n.motion_scale);
	get(0x6f8, n.render.w);
	get(0x6fc, n.render.h);
	get(0x700, n.output.w);
	get(0x704, n.output.h);
	get(0x708, n.sharpen);
	get(0x70c, n.sharpness);
	get(0x710, n.frame_ms);
	get(0x714, n.pre_exposure);
	get(0x718, n.reset);
	get(0x71c, n.near_plane);
	get(0x720, n.far_plane);
	get(0x724, n.fov_y);
	get(0x728, n.metres_per_unit);
	return n;
}

} // namespace Picture::Fsr3Description
