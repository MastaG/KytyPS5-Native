#include "graphics/picture/titles/resolutionTable.h"
#include "picture/check.h"

#include <algorithm>
#include <cstring>
#include <vector>

using namespace Picture;
using namespace Picture::Titles;

namespace {
constexpr Size k4K {3840, 2160};

// The game's side: it renders at the entry it is held at, but not above its mode's best; free, at `own`.
struct Game {
	uint32_t sizes[32] {};
	int32_t  held  = -1;
	uint32_t now[2] {};
	int32_t  entry = 0;
	int      best = 0, own = 5;

	Game() {
		for (int i = 0; i < 16; i++) Put(i, LevelSize(i));
	}
	void Put(int at, Size s) {
		sizes[at * 2]     = s.w;
		sizes[at * 2 + 1] = s.h;
	}
	void Renders() {
		entry  = std::max(best, held < 0 ? own : held);
		now[0] = sizes[entry * 2];
		now[1] = sizes[entry * 2 + 1];
	}
	ResolutionTable::Place Place() { return {sizes, &held, now, &entry}; }
};
struct Play {
	Game                               game;
	ResolutionTable                    table;
	int                                wanted = kNoLevel, after_best = kNoLevel;
	std::vector<ResolutionTable::Best> found;

	void Frames(int n, Size output = k4K) {
		for (int i = 0; i < n; i++) {
			table.Frame(game.Place(), wanted, output, [this](const ResolutionTable::Best& b) {
				found.push_back(b);
				return wanted = after_best != kNoLevel ? after_best : wanted;
			});
			game.Renders();
		}
	}
};
} // namespace

PICTURE_TEST(ResolutionTableHoldsTheLevel) {
	Play p;
	p.Frames(2);
	CHECK(p.game.held == -1);
	p.wanted = 10;
	p.Frames(1);
	CHECK(p.game.held == 10 && p.game.now[1] == 1440 && p.game.sizes[31] == 1080);
	p.wanted = 20; // below the table: in the last entry's place
	p.Frames(1);
	CHECK(p.game.held == 15 && p.game.sizes[30] == 1280 && p.game.sizes[31] == 720 && p.game.now[1] == 720);
	p.wanted = 15;
	p.Frames(1);
	CHECK(p.game.held == 15 && p.game.sizes[30] == 1920 && p.game.sizes[31] == 1080);
	p.wanted = 24;
	p.Frames(1);
	p.wanted = kNoLevel; // the game's own table again
	p.Frames(1);
	CHECK(p.game.held == -1 && p.game.sizes[31] == 1080);
	p.wanted = kLevelLowest + 1; // a size between the steps (LevelToSet): this game has none, so it is as if nothing was asked for
	p.Frames(50);
	CHECK(p.game.held == -1 && p.game.sizes[31] == 1080 && p.found.empty());
}

PICTURE_TEST(ResolutionTableOnlyAt4K) {
	Play p;
	p.wanted = 10;
	static int told = 0;
	LogSetSink([](const char* line) { told += std::strstr(line, "skipped\":\"output 1920x1080: presets") != nullptr ? 1 : 0; });
	p.Frames(3, {}); // no output seen yet
	CHECK(p.game.held == -1 && told == 0);
	p.wanted = kNoLevel;
	p.Frames(1, {1920, 1080});
	CHECK(told == 0); // nothing is asked for that could be missed
	p.wanted = 0;
	p.Frames(3, {1920, 1080});
	CHECK(p.game.held == -1 && told == 1);
	LogSetSink(nullptr);
	p.wanted = 10;
	p.table.FindBest();
	p.Frames(1, {1920, 1080});
	CHECK(!p.table.Finding() && p.found.empty());
	p.Frames(1);
	CHECK(p.game.held == 10);
	p.table.FindBest();
	p.Frames(2);
	CHECK(p.table.Finding() && p.game.held == 0);
	p.Frames(1, {2560, 1440}); // the output changed under the look
	CHECK(!p.table.Finding() && p.game.held == -1);
}

// A start asks before the first frame, and the output is seen at the end of that one.
PICTURE_TEST(ResolutionTableLooksOnceTheOutputIsSeen) {
	Play p;
	p.game.best  = 5;
	p.after_best = 12;
	p.table.FindBest();
	p.Frames(3, {});
	CHECK(p.table.Finding() && p.found.empty() && p.game.held == -1);
	p.Frames(6);
	CHECK(p.found.size() == 1 && p.found[0].level == 5 && !p.table.Finding() && p.game.held == 12);
}

PICTURE_TEST(ResolutionTableFindsTheBest) {
	Play p;
	p.game.best = 5; // 1800 lines
	p.after_best = 12;
	p.table.FindBest();
	CHECK(p.table.Finding() && p.table.BestLevel() == kNoLevel);
	p.Frames(5);
	CHECK(p.found.empty() && p.game.held == 0 && p.table.Finding()); // held at 4K, and the game stays at 1800
	p.Frames(1);
	CHECK(p.found.size() == 1 && p.found[0].lines == 1800 && p.found[0].level == 5 && p.found[0].entry == 5 && p.found[0].steady);
	CHECK(!p.table.Finding() && p.table.BestLevel() == 5 && p.game.held == 12); // the answer holds from this frame on
}

PICTURE_TEST(ResolutionTableNamesTheBest) {
	const auto level = [](Size size) {
		Play p;
		p.game.Put(0, size); // what holding it at 4K comes to
		p.table.FindBest();
		p.Frames(6);
		CHECK(p.found.size() == 1 && p.found[0].lines == size.h && p.table.BestLevel() == p.found[0].level);
		return p.found.empty() ? -2 : p.found[0].level;
	};
	CHECK(level({3840, 2160}) == 0 && level({1920, 1080}) == 15);
	CHECK(level({1792, 1008}) == kNoLevel && level({2560, 1500}) == kNoLevel); // below the table, and between its sizes
	CHECK(level({3840, 2200}) == kNoLevel);
}

PICTURE_TEST(ResolutionTableGivesUpLooking) {
	Play p;
	p.table.FindBest();
	for (int i = 0; i < 40; i++) {
		CHECK(p.found.empty());
		p.Frames(1);
		p.game.now[1] = 1500 + static_cast<uint32_t>(i); // never two frames the same
	}
	CHECK(p.found.size() == 1 && !p.found[0].steady && p.found[0].level == kNoLevel);
	CHECK(p.table.BestLevel() == kNoLevel && !p.table.Finding());
}

PICTURE_TEST(ResolutionTableNoticesAClamp) {
	Play p;
	p.wanted = 5;
	p.Frames(50);
	CHECK(p.found.empty()); // it renders at what it is held at
	p.game.best = 10;       // the player takes another graphics mode
	p.Frames(30);
	CHECK(p.found.empty());
	p.Frames(1);
	CHECK(p.found.size() == 1 && p.found[0].level == 10 && p.found[0].steady && p.table.BestLevel() == 10);
	p.Frames(100);
	CHECK(p.found.size() == 1); // said once
	p.game.best = 0;
	p.Frames(2);
	p.game.best = 10;
	p.Frames(100);
	CHECK(p.found.size() == 1); // and not again when the player comes back to that mode: it is known
	p.game.best = 0;
	p.Frames(2);
	p.game.best = 7;
	p.Frames(29);
	p.game.best = 0;
	p.Frames(2);
	p.game.best = 7;
	p.Frames(29);
	CHECK(p.found.size() == 1); // never 30 in a row
}

PICTURE_TEST(ResolutionTableKnowsWhatIsNoClamp) {
	Play p;
	p.wanted = 5;
	p.Frames(2);
	for (const uint32_t lines: {0u, 1008u, 1079u}) { // memory not written yet, and sizes of another table
		for (int i = 0; i < 100; i++) {
			p.game.now[1] = lines;
			p.Frames(1);
		}
		CHECK(p.found.empty());
	}
	for (int i = 0; i < 30; i++) {
		p.game.now[1] = 1080; // the table's lowest is one
		p.Frames(1);
	}
	CHECK(p.found.size() == 1 && p.found[0].level == 15);
}

PICTURE_TEST(ResolutionTableWatchesTheGame) {
	Play p;
	p.game.Renders();
	p.game.own = 10;
	p.Frames(400);
	p.game.own = 3;
	p.Frames(500); // the end of the first 900
	auto seen = p.table.Seen();
	CHECK(seen.now == 1944 && seen.lowest == 1440 && seen.highest == 1944);
	p.game.own = 5;
	p.Frames(890);
	seen = p.table.Seen();
	CHECK(seen.now == 1800 && seen.lowest == 1440 && seen.highest == 1944); // the 900 before still count
	p.Frames(20);
	seen = p.table.Seen();
	CHECK(seen.lowest == 1800 && seen.highest == 1944); // (one frame of 1944 in the second 900: it shows a change a frame later)
	p.wanted = 10;
	p.Frames(2);
	seen = p.table.Seen();
	CHECK(seen.now == 1440 && seen.lowest == 0 && seen.highest == 0); // held: nothing of it is the game's choice
	p.wanted = 0; // the largest level holds it too
	p.Frames(3);
	CHECK(p.table.Seen().now == 2160 && p.table.Seen().lowest == 0);
	const auto show = [&p](uint32_t lines) {
		p.game.now[1] = lines;
		p.table.Frame(p.game.Place(), kNoLevel, k4K, nullptr);
		return p.table.Seen();
	};
	for (const uint32_t lines: {0u, 359u, 2161u}) { // memory it has not written yet
		seen = show(lines);
		CHECK(seen.now == 2160 && seen.lowest == 0);
	}
	CHECK(show(360).now == 360 && show(2160).now == 2160 && p.table.Seen().lowest == 360);
}
