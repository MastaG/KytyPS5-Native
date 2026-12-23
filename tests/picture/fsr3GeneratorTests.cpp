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
	const Size g {1280, 720};
	CHECK(GuidesUsable(g, g, 1.0f, 33.3f) && !GuidesUsable(g, {1280, 719}, 1.0f, 33.3f));
	const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
	CHECK(!GuidesUsable(g, g, nan, 33.3f) && !GuidesUsable(g, g, inf, 33.3f) && !GuidesUsable(g, g, 0.0f, 33.3f) && !GuidesUsable(g, g, 1.0f, 0.0f));
}
