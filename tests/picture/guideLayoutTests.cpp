#include "graphics/picture/framegen/guideLayout.h"
#include "picture/check.h"

#include <algorithm>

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

// Against the arithmetic FgInit and GuideFactor of nativeUpscaler.cpp have, for the sizes titles use and those around them.
PICTURE_TEST(GuideLayoutAsBefore) {
	for (const uint32_t lines: {360u, 720u, 1080u, 2160u}) {
		for (const uint32_t planes: {2u, 4u}) {
			for (const Size out: {Size {}, Size {1920, 1080}, Size {3840, 2160}}) {
				for (uint32_t render_h = 0; render_h <= 9000; render_h += 37) {
					for (const uint32_t render_w: {render_h, render_h * 16 / 9, render_h * 16 / 9 + 1, render_h * 43 / 18, 3840u}) {
						const GuideLayout l  = LayOutGuides({{render_w, render_h}, lines, 6, planes, out});
						const uint32_t    rw = std::clamp<uint32_t>(render_w, 64, 8192), rh = std::clamp<uint32_t>(render_h, 64, 8192);
						const uint32_t    cap_h       = std::min<uint32_t>(rh, lines);
						const uint32_t    cap_w       = std::min<uint32_t>(rw, static_cast<uint32_t>((static_cast<uint64_t>(lines) * rw + rh - 1) / rh) + 2);
						const uint32_t    pitch       = ((cap_w * 4u + 255u) & ~255u) / 4u;
						const uint64_t    plane_bytes = (static_cast<uint64_t>(pitch) * cap_h * 4u + 0xffffu) & ~0xffffull;
						const uint64_t    hl_base     = plane_bytes * planes * 6;
						const uint64_t    hl_bytes    = out.w != 0 ? (static_cast<uint64_t>(out.w) * out.h * 4u + 0xffffu) & ~0xffffull : 0;
						CHECK((l.plane == Size {cap_w, cap_h}) && l.pitch == pitch && l.plane_bytes == plane_bytes);
						CHECK(l.hud_base == hl_base && l.hud_bytes == hl_bytes && l.total == hl_base + hl_bytes * 6);
						for (const uint32_t now: {360u, 720u, 1080u}) { // (the lines asked later, with the buffer as it is)
							const uint32_t w = render_w, h = render_h;
							uint32_t       f = std::max<uint32_t>(1, (h + now - 1) / now);
							while (f < 16 && cap_h != 0 && ((w + f - 1) / f > cap_w || (h + f - 1) / f > cap_h)) f++;
							CHECK(GuideFactor({w, h}, now, l.plane) == f);
						}
					}
				}
			}
		}
	}
}
