#include "graphics/picture/upscale/usableNumbers.h"
#include "picture/check.h"

#include <limits>

using namespace Picture::Upscale;

namespace {
constexpr float kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();

FrameNumbers Some() {
	FrameNumbers n;
	n.jitter[0] = 0.25f, n.jitter[1] = -0.5f;
	n.motion_scale[0] = -1920, n.motion_scale[1] = -1080;
	n.pre_exposure = 0.02f, n.frame_ms = 33;
	n.sharpen = 1, n.sharpness = 0.75f;
	return n;
}
bool Same(const FrameNumbers& a, const FrameNumbers& b) {
	return a.jitter[0] == b.jitter[0] && a.jitter[1] == b.jitter[1] && a.motion_scale[0] == b.motion_scale[0] && a.motion_scale[1] == b.motion_scale[1] &&
	       a.pre_exposure == b.pre_exposure && a.frame_ms == b.frame_ms && a.sharpen == b.sharpen && a.sharpness == b.sharpness && a.reset == b.reset;
}
} // namespace

// What is a number stays as the game gave it, sensible or not: that is for the server to judge.
PICTURE_TEST(NumbersStay) {
	UsableNumbers usable;
	FrameNumbers  n = Some();
	CHECK(usable.Mend(n).empty() && Same(n, Some()));
	FrameNumbers none; // all zero
	CHECK(usable.Mend(none).empty() && Same(none, {}));
}

PICTURE_TEST(NumbersNotFinite) {
	for (const float bad: {kNan, kInf, -kInf}) {
		UsableNumbers usable;
		const auto    mended = [&](auto set, const char* what) {
			FrameNumbers n = Some();
			set(n);
			CHECK(usable.Mend(n) == what);
			return n;
		};
		// Before the game has given one.
		FrameNumbers n = mended([&](auto& f) { f.motion_scale[1] = f.pre_exposure = f.frame_ms = bad; }, "motion_scale pre_exposure frame_ms");
		CHECK(n.motion_scale[0] == -1920 && n.motion_scale[1] == 0 && n.pre_exposure == 1 && n.frame_ms > 16.6f && n.frame_ms < 16.7f);
		// After that: the last one, however long this goes on, and each on its own.
		(void)mended([](auto&) {}, "");
		for (int i = 0; i < 2; i++) {
			n = mended([&](auto& f) { f.motion_scale[0] = f.motion_scale[1] = f.pre_exposure = f.frame_ms = bad; }, "motion_scale motion_scale pre_exposure frame_ms");
			CHECK(Same(n, Some()));
		}
		// The former jitter would be a wrong one. And no other frame's history is given up.
		n = mended([&](auto& f) { f.jitter[1] = bad; }, "jitter");
		CHECK(n.jitter[0] == 0.25f && n.jitter[1] == 0 && n.reset == 0 && n.pre_exposure == 0.02f);
		n = mended([&](auto& f) { f.jitter[0] = f.jitter[1] = bad; }, "jitter jitter");
		CHECK(n.jitter[0] == 0 && n.jitter[1] == 0);
		n = mended([&](auto& f) { f.sharpness = bad; }, "sharpness");
		CHECK(n.sharpen == 0 && n.sharpness == 0);
	}
}
