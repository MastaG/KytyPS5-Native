#include "graphics/picture/adapters/temporalChecks.h"

#include "picture/check.h"
#include "picture/images.h"

#include <cmath>
#include <cstring>

using namespace Picture;
using namespace Picture::Adapters;
using namespace Picture::Upscale;
using namespace PictureTests;

namespace {
constexpr TaaFormats kFormats {.color = kRgba16f, .depth = kR32f, .motion = kRg16f, .output = kRgba16f};
constexpr uint64_t   kColorVa = 0x200000000ull, kDepthVa = 0x300000000ull, kMotionVa = 0x400000000ull, kOutputVa = 0x100000000ull;

struct Views {
	Gpu::Texture color, depth, motion, output;
	Views(uint32_t w, uint32_t h)
	    : color(Image(w, h, kRgba16f, kColorVa)), depth(Image(w, h, kR32f, kDepthVa)), motion(Image(w, h, kRg16f, kMotionVa)),
	      output(Image(w, h, kRgba16f, kOutputVa)) {}
	bool Exact(Size render) const { return ExactViews(kFormats, color, depth, motion, output, render); }
	bool Takes(const Gpu::Texture& mask) const { return ReactiveMaskView(mask, color, depth, motion, output, {2560, 1440}); }
};

// Captured from PPSA38500's constants at 1920 x 1080: near 0.15, far 10000.
struct Projection {
	float m[16] {};
	Projection() {
		m[0]  = 3.515013f;
		m[5]  = 6.248912f;
		m[8]  = 0.0001953125f; // the jitter
		m[9]  = 0.0002400548f;
		m[10] = 1.500023e-05f;
		m[11] = -1.0f;
		m[14] = 0.1500023f;
	}
	bool Read(CameraPlanes* out, uint32_t w = 1920, uint32_t h = 1080) const { return ExtractReversedZCamera(m, w, h, out); }
	bool RefusedWith(unsigned at, float v) const {
		Projection   p = *this;
		CameraPlanes out;
		p.m[at] = v;
		return !p.Read(&out);
	}
};
bool Near(float a, float b, float by) {
	return std::fabs(a - b) < by;
}
} // namespace

PICTURE_TEST(ConventionDisplayFlags) {
	CHECK(DisplayFlags(0x79, true) == 0x158 && DisplayFlags(0x79, false) == 0x58);
	CHECK(DisplayFlags(0x179, false) == 0x58); // the flag is taken away as well
}

PICTURE_TEST(ConventionCameraPlanes) {
	const CameraPlanes cam {.near_plane = 0.15f, .far_plane = 10000.0f, .fov_y = 0.5f, .infinite = false};
	float              n = 0, f = 0, v = 0;
	ApplyCameraPlanes(cam, kInverted | kInfinite | kDynamic | kPerceptual, &n, &f, &v);
	CHECK(n == 1e30f && f == 0.15f && v == 0.5f);
	ApplyCameraPlanes(cam, kInverted | kDynamic, &n, &f, &v);
	CHECK(n == 10000.0f && f == 0.15f);
	ApplyCameraPlanes(cam, kDynamic, &n, &f, &v);
	CHECK(n == 0.15f && f == 10000.0f);
	ApplyCameraPlanes(CameraPlanes {.near_plane = 0.25f, .far_plane = 7.0f}, kInverted, &n, &f, &v); // infinite by itself
	CHECK(n == 1e30f && f == 0.25f);
}

PICTURE_TEST(ChecksOffsets) {
	CHECK(ValidOffsets(-0.5f, 0.25f, 1920, -1080));
	CHECK(!ValidOffsets(NAN, 0, 1, 1) && !ValidOffsets(0.51f, 0, 1, 1) && !ValidOffsets(0, 0.51f, 1, 1));
	CHECK(!ValidOffsets(0, 0, 0, 1) && !ValidOffsets(0, 0, 1, 0) && !ValidOffsets(0, 0, INFINITY, 1));
	CHECK(JitterPlausible(-0.5f, 0.5f) && JitterPlausible(0.0f, 1.12f) && JitterPlausible(2.0f, -2.0f));
	CHECK(!JitterPlausible(1914.0f, 0) && !JitterPlausible(0, -2.01f) && !JitterPlausible(NAN, 0) && !JitterPlausible(0, INFINITY));
}

PICTURE_TEST(ChecksExactViews) {
	const Views good(2560, 1440);
	CHECK(good.Exact({2560, 1440}) && !good.Exact({1920, 1080}));
	Views v  = good;
	v.output = Image(3840, 2160, kRgba16f, kOutputVa); // larger than the render size
	CHECK(!v.Exact({2560, 1440}));
	v        = good;
	v.output = Image(2560, 1440, 10, kOutputVa);
	CHECK(!v.Exact({2560, 1440}));
	v        = good;
	v.motion = Image(2560, 1440, kRg16f, kOutputVa); // the same memory
	CHECK(!v.Exact({2560, 1440}));
	v = good;
	v.motion.fields[3] ^= 8u; // read in another order
	CHECK(!v.Exact({2560, 1440}));
	CHECK(Views(2944, 1656).Exact({2944, 1656}) && Views(3840, 2160).Exact({3840, 2160}) && !Views(4096, 2304).Exact({4096, 2304}));
	CHECK(!Views(16, 16).Exact({16, 16}));
}

PICTURE_TEST(ChecksReactiveMask) {
	const Views  v(2560, 1440);
	Gpu::Texture mask = Image(2560, 1440, kR8, 0x500000000ull);
	CHECK(v.Takes(mask) && !v.Takes({}));
	CHECK(!v.Takes(Image(2560, 1440, 10, 0x500000000ull)) && !v.Takes(Image(1920, 1080, kR8, 0x500000000ull)));
	for (const uint64_t taken: {kColorVa, kDepthVa, kMotionVa, kOutputVa}) CHECK(!v.Takes(Image(2560, 1440, kR8, taken)));
	mask.fields[3] ^= 1u; // not read from R
	CHECK(!v.Takes(mask));
}

PICTURE_TEST(ChecksProjection) {
	const Projection live;
	CameraPlanes     cam;
	CHECK(live.Read(&cam) && !cam.infinite);
	CHECK(Near(cam.near_plane, 0.15f, 1e-4f) && Near(cam.far_plane, 10000.0f, 1.0f) && Near(cam.fov_y, 2.0f * std::atan(1.0f / 6.248912f), 1e-5f));
	CHECK(live.Read(&cam, 2560, 1440) && !live.Read(&cam, 2560, 1080) && !live.Read(&cam, 0, 0));
	Projection infinite;
	infinite.m[10] = 0;
	infinite.m[14] = 0.25f;
	CHECK(infinite.Read(&cam) && cam.infinite && cam.near_plane == 0.25f && cam.far_plane == 1e30f);
	CHECK(live.RefusedWith(11, 1.0f) && live.RefusedWith(15, 1.0f)); // left-handed, not a perspective
	CHECK(live.RefusedWith(0, 6.248912f) && live.RefusedWith(14, -0.15f) && live.RefusedWith(5, NAN) && live.RefusedWith(10, 1.0f));
	const float unread[16] {};
	CHECK(!ExtractReversedZCamera(unread, 1920, 1080, &cam) && !ExtractReversedZCamera(nullptr, 1920, 1080, &cam));
}

PICTURE_TEST(ChecksHistory) {
	const History h {1, 4, 1920, 1080, 2.0}, next {2, 4, 1920, 1080, 2.033};
	CHECK(History {}.Reset(h, false) && !h.Reset(next, false) && h.Reset(next, true));
	CHECK(h.Reset({3, 4, 1920, 1080, 2.033}, false) && h.Reset({2, 5, 1920, 1080, 2.033}, false)); // a frame missed; another owner
	CHECK(h.Reset({2, 4, 2560, 1440, 2.033}, false) && h.Reset({2, 4, 1920, 1080, 2.101}, false) && h.Reset({2, 4, 1920, 1080, 2.0}, false));
	CHECK(h.FrameMs(2.02) > 19.9f && h.FrameMs(2.02) < 20.1f);
	CHECK(h.FrameMs(2.2) == 1000.0f / 60 && h.FrameMs(2.0005) == 1000.0f / 60 && History {}.FrameMs(0.05) == 1000.0f / 60);
}
