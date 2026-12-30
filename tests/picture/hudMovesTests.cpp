// The numbers of the HUD that goes with the scene (graphics/picture/framegen/hud): cells, memory, constants, which frames are a pair.
#include "graphics/picture/framegen/hud/memoryNeed.h"
#include "graphics/picture/framegen/hud/rules.h"
#include "picture/check.h"

#include <cmath>

using namespace Picture::FrameGen;
using Picture::Size;

PICTURE_TEST(HudCells) {
	const auto is = [](Size picture, uint32_t cell, Size cells) {
		const auto grid = Hud::GridFor(picture);
		return grid.cell == cell && grid.cells == cells;
	};
	CHECK(is({3840, 2160}, 8, {480, 270}) && is({2560, 1440}, 8, {320, 180}) && is({3440, 1440}, 8, {430, 180}));
	CHECK(is({1920, 1080}, 4, {480, 270}) && is({1280, 720}, 4, {320, 180}) && is({1919, 1079}, 4, {480, 270}));
	CHECK(is({7680, 4320}, 16, {480, 270}) && is({64, 64}, 4, {16, 16}));
	// One buffer: 2.0 MiB at most for any picture there is, a 16th of one picture at 4K.
	CHECK(Hud::BytesFor({3840, 2160}) == 480 * 270 * 16 + 160 + 224 + 512 * 160 + 64 && Hud::BytesFor({3840, 2160}) == Hud::BytesFor({1920, 1080}));
	CHECK(Hud::BytesFor({3840, 2160}) * 15 < 3840ull * 2160 * 4 && Hud::BytesFor({2560, 1440}) < 1024 * 1024);
}

PICTURE_TEST(HudConstants) {
	const Hud::Limits limits {.weigh = Hud::Limits::Weigh::Fsr3Pq, .lo = 0.0015f, .peak = 1000};
	const auto        c = Hud::ConstantsFor({3840, 2160}, true, limits, {.offset = 8192, .pitch = 1024, .size = {960, 540}, .scale = {0.5f, -0.5f}});
	CHECK(c.size[0] == 3840 && c.grid[1] == 270 && c.cell == 8 && c.motion == 2048 && c.motion_row == 1024 && c.motion_size[0] == 960);
	// previous = current + vector * scale, in pixels of the plane: what stands there has come the other way, 4 pixels of the picture for each of the plane's
	CHECK(c.motion_way[0] == -2.0f && c.motion_way[1] == 2.0f && c.weigh == 2 && c.t == 0);
	CHECK(std::fabs(c.strong * 1023 - 2.5f) < 1e-4f && std::fabs(Hud::ConstantsFor({1920, 1080}, false, limits, {}).strong * 255 - 2.5f) < 1e-4f);
	CHECK(Hud::ConstantsFor({1920, 1080}, false, limits, {}).motion_way[0] == 0); // (no vectors: no way, not one without a number)
}

PICTURE_TEST(HudPairs) {
	Hud::Pair p;
	CHECK(!p.Moves());
	const auto a = p.Looked(true); // nothing before it
	CHECK(!a.follows && !p.Moves());
	const auto b = p.Looked(true);
	CHECK(b.follows && p.Moves() && b.turn != a.turn);
	const auto c = p.Looked(false); // the generator's history begins with it
	CHECK(!c.follows && !p.Moves() && c.turn == a.turn);
	CHECK(p.Looked(true).follows);
	p.Broken(); // a frame that was not looked at
	CHECK(!p.Moves() && !p.Looked(true).follows && p.Looked(true).follows);
}

PICTURE_TEST(HudSwitches) {
	static_assert(Hud::WishFor(true, false) == Hud::Wish::On && Hud::WishFor(true, true) == Hud::Wish::OnSkip);
	static_assert(Hud::WishFor(false, true) == Hud::Wish::Off && Hud::WishFor(false, false) == Hud::Wish::Off);
}

PICTURE_TEST(HudCountsInWords) {
	const Hud::Counts before {.still = 1, .moved = 2, .pairs = 1}, now {.still = 7, .moved = 5, .alike = 3, .pairs = 4, .stray = 9};
	const auto        text = Hud::Text(now, before);
	CHECK(text.starts_with("3 pairs of frames: 6 elements stood still, 3 went with the scene;") && text.find("3 that could be several") != std::string::npos);
}
