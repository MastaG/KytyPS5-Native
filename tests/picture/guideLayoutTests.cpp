#include "graphics/picture/framegen/guideLayout.h"
#include "picture/check.h"

using namespace Picture;
using namespace Picture::FrameGen;

PICTURE_TEST(GuideLayoutOfARun) {
	// PPSA01547 with a calibration and a picture without HUD, up to 4K: a run's line framegen_guides says capacity 1282 x 720, 293732352 bytes.
	const GuideLayout l = LayOutGuides({.render = {3840, 2160}, .lines = 720, .sets = 6, .planes = 4, .without_hud = {3840, 2160}});
	CHECK((l.plane == Size {1282, 720}) && l.total == 293732352);
	CHECK(l.pitch == 1344 && l.plane_bytes == 60 * 0x10000); // 1282 x 4 bytes, rows at multiples of 256
	CHECK(l.hud_base == 24 * l.plane_bytes && l.hud_bytes == 507 * 0x10000 && l.total == l.hud_base + 6 * l.hud_bytes);
}

PICTURE_TEST(GuideLayoutSizes) {
	const auto plane = [](Size render, uint32_t lines) { return LayOutGuides({.render = render, .lines = lines, .sets = 6, .planes = 2}).plane; };
	CHECK((plane({1920, 1080}, 1080) == Size {1920, 1080})); // never larger than the render size
	CHECK((plane({1280, 720}, 720) == Size {1280, 720}));
	CHECK((plane({960, 540}, 720) == Size {960, 540}));
	CHECK((plane({3840, 2160}, 720) == Size {1282, 720}));
	CHECK((plane({3440, 1440}, 720) == Size {1722, 720}));   // wider than 16:9: as wide as its own aspect
	CHECK((plane({1366, 768}, 720) == Size {1283, 720}));    // 1280.6 rounds up before the 2 more
	CHECK((plane({0, 0}, 720) == Size {64, 64}) && (plane({20000, 20000}, 9000) == Size {8192, 8192})); // a size nobody has said yet, or nonsense
}

PICTURE_TEST(GuideLayoutWithoutHudPicture) {
	const GuideLayout l = LayOutGuides({.render = {1920, 1080}, .lines = 720, .sets = 6, .planes = 2});
	CHECK(l.hud_bytes == 0 && l.total == l.hud_base && l.total == 12 * l.plane_bytes);
	const GuideLayout even = LayOutGuides({.render = {64, 256}, .lines = 720, .sets = 1, .planes = 1, .without_hud = {128, 128}});
	CHECK(even.pitch == 64 && even.plane_bytes == 0x10000 && even.hud_bytes == 0x10000 && even.total == 0x20000); // exact sizes are not rounded further
}

PICTURE_TEST(GuideFactorFits) {
	CHECK(GuideFactor({1920, 1080}, 720, {}) == 2 && GuideFactor({1280, 720}, 720, {}) == 1 && GuideFactor({1282, 721}, 720, {}) == 2);
	CHECK(GuideFactor({3840, 2160}, 720, {}) == 3 && GuideFactor({640, 360}, 720, {}) == 1);
	CHECK(GuideFactor({1920, 1080}, 1080, {1282, 720}) == 2); // more lines asked than the buffer was made for
	CHECK(GuideFactor({2560, 1080}, 1080, {1282, 1080}) == 2); // too wide counts as well
	CHECK(GuideFactor({2564, 1440}, 720, {1282, 720}) == 2 && GuideFactor({2565, 1440}, 720, {1282, 720}) == 3); // to the element
	CHECK(GuideFactor({8192, 8192}, 720, {64, 64}) == 16); // does not fit: the caller sees it at 16
}

// Every render size up to the one the buffer was made for fits at the factor it gets (the reason for the 2 more elements).
PICTURE_TEST(GuideFactorOfSmallerFrames) {
	const Size plane = LayOutGuides({.render = {3840, 2160}, .lines = 720, .sets = 6, .planes = 2}).plane;
	for (uint32_t h = 64; h <= 2160; h++) {
		const Size     render {(h * 16 + 8) / 9, h};
		const uint32_t f = GuideFactor(render, 720, plane);
		CHECK(f == (h + 719) / 720 && (render.w + f - 1) / f <= plane.w && (h + f - 1) / f <= plane.h);
	}
}

PICTURE_TEST(FrameGenCost) {
	const auto cost = [](uint32_t planes, Size without_hud) {
		return CostOf(LayOutGuides({.render = {3840, 2160}, .lines = 720, .sets = 6, .planes = planes, .without_hud = without_hud}));
	};
	const Cost plain = cost(2, {}), hud = cost(2, {3840, 2160}), calibrated = cost(4, {3840, 2160});
	CHECK(plain.given_back == 175 && plain.kept == 33 + 45);
	CHECK(hud.given_back == 175 + 64 && hud.kept == 33 + 236); // six pictures without HUD in the buffer, two at the presenter
	CHECK(calibrated.given_back == hud.given_back && calibrated.kept == 33 + 281);
	CHECK(hud.given_back + hud.kept >= 470 && calibrated.given_back + calibrated.kept <= 580); // as measured
}

PICTURE_TEST(GuideLinesByMode) {
	CHECK(GuideLines(false, 1080, 0) == 720 && GuideLines(false, 540, 0) == 540); // more would not make better pictures
	CHECK(GuideLines(true, 1080, 0) == 1080 && GuideLines(true, 1080, 1440) == 1080); // a calibration needs what the title's profile says
	CHECK(GuideLines(false, 540, 1440) == 1440 && GuideLines(false, 1080, 360) == 360); // the player's number is not limited by the title
}

PICTURE_TEST(GuidePlacesDoNotOverlap) {
	const GuideLayout l = LayOutGuides({.render = {3840, 2160}, .lines = 720, .sets = 6, .planes = 4, .without_hud = {3840, 2160}});
	CHECK(l.PlaneAt(0, 0) == 0 && l.PlaneAt(0, 1) == l.plane_bytes && l.PlaneAt(1, 0) == 4 * l.plane_bytes);
	CHECK(l.PlaneAt(5, 3) + l.plane_bytes == l.PictureAt(0) && l.PictureAt(5) + l.hud_bytes == l.total);
	CHECK((l.without_hud == Size {3840, 2160}) && l.planes == 4);
}

PICTURE_TEST(GuideSizesRoundUp) {
	CHECK((Reduced({2560, 1440}, 2) == Size {1280, 720}) && (Reduced({2561, 1441}, 2) == Size {1281, 721}) && (Reduced({7, 7}, 1) == Size {7, 7}));
}

PICTURE_TEST(FrameGenCostToStart) {
	const Cost cost {.given_back = 239, .kept = 269};
	CHECK(cost.ToStart(false) == 508 && cost.ToStart(true) == 239); // the guide buffer is made once
}
