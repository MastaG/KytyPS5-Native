#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "picture/check.h"

#include <limits>

using namespace Picture::FrameGen::Fsr3;
using Picture::Size;

PICTURE_TEST(Fsr3Fallbacks) {
	Settings s;
	CHECK(Fallbacks(s) == (std::array<float, 3> {15.0f, 0.10f, 0.30f}));
	s.local_strength = 0.5f;
	s.edge           = false;
	CHECK(Fallbacks(s)[0] == 12.5f);
	s.occluder = false;
	CHECK(Fallbacks(s)[0] == 8.5f);
	s.steady = false;
	CHECK(Fallbacks(s)[0] == 0.5f);
}

PICTURE_TEST(Fsr3Sizes) {
	CHECK(FlowSize({3840, 2160}, 2) == (Size {1920, 1080}) && FlowSize({3841, 3}, 4) == (Size {960, 1}));
	CHECK(!IsShrunk({3840, 2160}, 0) && IsShrunk({3840, 2160}, 1080) && !IsShrunk({1920, 1080}, 1080));
	CHECK(ShrunkSize({3840, 2160}, 1080) == (Size {1920, 1080}) && ShrunkSize({3440, 1440}, 720) == (Size {1720, 720}));
	CHECK(LargeEnough({64, 64}) && !LargeEnough({63, 64}) && !LargeEnough({64, 63}));
}

PICTURE_TEST(Fsr3GuidesUsable) {
	const auto with = [](auto change) {
		Picture::FrameGen::GuideFrame f;
		f.depth = f.motion = {4096, 1280, 720, 1280};
		f.fov_y            = 1.0f;
		f.frame_ms         = 33.3f;
		f.mv_scale[0] = f.mv_scale[1] = 1280.0f;
		change(f);
		return GuidesUsable(f);
	};
	CHECK(with([](auto&) {}));
	CHECK(!with([](auto& f) { f.motion.height = 719; }) && !with([](auto& f) { f.motion.width = 1279; }));
	CHECK(!with([](auto& f) { f.depth.width = f.motion.width = 0; }) && !with([](auto& f) { f.depth.height = f.motion.height = 0; }));
	CHECK(!with([](auto& f) { f.fov_y = 0.0f; }) && !with([](auto& f) { f.frame_ms = 0.0f; }));
	for (const float none: {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
		CHECK(!with([&](auto& f) { f.fov_y = none; }) && !with([&](auto& f) { f.frame_ms = none; }));
		CHECK(!with([&](auto& f) { f.jitter[0] = none; }) && !with([&](auto& f) { f.jitter[1] = none; }));
		CHECK(!with([&](auto& f) { f.mv_scale[0] = none; }) && !with([&](auto& f) { f.mv_scale[1] = none; }));
	}
}

PICTURE_TEST(Fsr3DepthConvention) {
	DepthConvention d;
	CHECK(d.Settled(3, false) == 3 && d.Settled(3, true) == 3);
	for (int i = 1; i < DepthConvention::kStands; i++) CHECK(d.Settled(1, true) == 3);
	CHECK(d.Settled(1, true) == 1 && d.Settled(1, true) == 1); // it has stood
	for (int i = 0; i < 200; i++) CHECK(d.Settled(i % 2 == 0 ? 3 : 1, true) == 1); // one that changes with every frame never counts
	for (int i = 0; i < 200; i++) CHECK(d.Settled(i % 2 == 0 ? 3 : 0, true) == 1);
	CHECK(d.Settled(2, false) == 2); // nothing is made for the old one
}
