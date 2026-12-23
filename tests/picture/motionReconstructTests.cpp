#include "graphics/picture/gpu/motionReconstruct.h"

#include "picture/check.h"

#include <cmath>
#include <cstring>

namespace Motion = Picture::Gpu::MotionReconstruct;

namespace {
constexpr Motion::Params kUe4 {.matrix_off = 1952, .velocity_scale = 4.008016f, .velocity_bias = -2.003975f};
bool Near(float a, float b) {
	return std::fabs(a - b) < 1e-5f;
}
} // namespace

PICTURE_TEST(MotionReconstructParams) {
	CHECK(kUe4.Valid() && !Motion::Params {}.Valid());
	const auto at = [](uint32_t off) { return Motion::Params {off, 4.0f, -2.0f}.Valid(); };
	CHECK(at(0x10000 - 64) && !at(0x10000 - 60) && !at(1954));
}

PICTURE_TEST(MotionReconstructTable) {
	uint32_t velocity[8], motion[8], depth[8], view[4];
	for (uint32_t i = 0; i < 8; i++) velocity[i] = 0x100 + i, motion[i] = 0x200 + i, depth[i] = 0x300 + i;
	for (uint32_t i = 0; i < 4; i++) view[i] = 0x400 + i;
	alignas(4) uint8_t table[Motion::kTableBytes + 4];
	std::memset(table, 0xc5, sizeof(table));
	Motion::WriteTable(table, velocity, motion, depth, view, kUe4);
	uint32_t w[Motion::kTableBytes / 4 + 1];
	std::memcpy(w, table, sizeof(w));
	CHECK(w[0] == 0x100 && w[7] == 0x107 && w[8] == 0x200 && w[16] == 0x300 && w[24] == 0x400 && w[27] == 0x403);
	CHECK(w[28] == 1952 && std::memcmp(&w[29], &kUe4.velocity_scale, 4) == 0 && std::memcmp(&w[30], &kUe4.velocity_bias, 4) == 0);
	CHECK(w[31] == 0 && w[32] == 0xc5c5c5c5u);
}

PICTURE_TEST(MotionReconstructPixel) {
	const float still[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
	float       uv[2];
	Motion::Ue4Motion(still, kUe4, 10, 20, 1920, 1080, 0.5f, 0, 0, uv);
	CHECK(Near(uv[0], 0) && Near(uv[1], 0));
	float moved[16];
	std::memcpy(moved, still, sizeof(moved));
	moved[12] = 0.25f; // the last frame's clip space lay a quarter to the right and half up
	moved[13] = 0.5f;
	Motion::Ue4Motion(moved, kUe4, 10, 20, 1920, 1080, 0.5f, 0, 0, uv);
	CHECK(Near(uv[0], -0.125f) && Near(uv[1], 0.25f));
	Motion::Ue4Motion(moved, kUe4, 10, 20, 1920, 1080, 0.5f, 0.6f, 0.4f, uv); // an object's own motion: the camera's is not added
	CHECK(Near(uv[0], (0.6f * 4.008016f - 2.003975f) * 0.5f) && Near(uv[1], (0.4f * 4.008016f - 2.003975f) * -0.5f));
}
