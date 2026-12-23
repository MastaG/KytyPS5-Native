// Which frame is late, and what the game's interval is (lateFrame.h).
#include "graphics/picture/framegen/lateFrame.h"
#include "picture/check.h"

#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>

using Picture::FrameGen::LateFrame;

namespace {
struct Watched {
	LateFrame late;
	double    interval = 0, grain = 0;
	// L for a late one, - for the others.
	std::string See(std::initializer_list<double> gaps, int times = 1) {
		std::string s;
		for (int i = 0; i < times; i++) {
			for (const double gap: gaps) {
				const bool is = late.Is(gap, interval, grain);
				if (!is) interval = late.Learned(gap, interval, grain, 0.2);
				s += is ? "L" : "-";
			}
		}
		return s;
	}
};
bool Near(double a, double b) {
	return std::abs(a - b) < 0.01;
}
} // namespace

PICTURE_TEST(LateFrameAlone) {
	Watched w;
	CHECK(w.See({33}, 10) == "----------" && Near(w.interval, 33));
	CHECK(w.See({66, 33, 33}) == "L--" && Near(w.interval, 33)); // the interval does not follow it
	CHECK(w.See({33}, 8) == "--------" && w.See({66, 66, 33}) == "LL-" && Near(w.interval, 33));
	CHECK(w.See({33}, 8) == "--------" && w.See({433, 33}) == "L-" && Near(w.interval, 33));
	CHECK(w.See({45, 35, 28}) == "---"); // not much longer: only slower
}

PICTURE_TEST(LateFrameNewRate) {
	Watched w;
	w.See({16.7}, 10);
	CHECK(w.See({34, 33, 35, 33}) == "LL--" && std::abs(w.interval - 33) < 1); // the third one says it, with the shortest of them
	CHECK(w.See({16.7}) == "-" && Near(w.interval, 16.7));                     // and at once when the game is fast again
	CHECK(w.See({16.7}, 8) == "--------" && w.See({40, 90, 60}) == "LL-" && Near(w.interval, 40));
}

PICTURE_TEST(LateFramePattern) { // long and short in turn: after a while none of them is late
	Watched w;
	w.See({25, 41}, 10);
	CHECK(w.See({25, 41}, 6) == "------------" && w.interval > 29 && w.interval < 37);
	Watched loading;
	loading.See({17}, 10);
	CHECK(loading.See({250, 17, 230, 17, 260, 17, 240, 17}) == "L-L-L-L-" && Near(loading.interval, 17)); // far too late is late every time
}

PICTURE_TEST(LateFrameGrain) { // counted in vblanks a frame may be one more or less without anything being wrong
	Watched w;
	w.grain = 1;
	CHECK(w.See({1, 1, 2, 1, 1, 1, 2, 1}, 4).find('L') == std::string::npos);
	Watched thirty;
	thirty.grain = 1;
	CHECK(thirty.See({2, 2, 2, 2, 3, 1, 2, 2}, 3).find('L') == std::string::npos && thirty.See({4, 2}) == "L-");
}

PICTURE_TEST(LateFrameLastingChange) { // a rate that changes a little: after five frames, whatever way; jitter is no change
	for (const auto& [from, to]: {std::pair {33.3, 41.7}, {41.7, 33.3}, {25.0, 31.2}, {16.7, 22.2}, {22.2, 16.7}}) {
		Watched w;
		w.See({from}, 30);
		CHECK(w.See({to}, 5) == "-----" && std::abs(w.interval - to) < 0.09 * to && w.See({to}, 5) == "-----" && std::abs(w.interval - to) < 0.03 * to);
	}
	Watched jitter;
	jitter.See({33}, 10);
	for (int i = 0; i < 40; i++) {
		jitter.See({37, 29, 35, 31, 33});
		CHECK(std::abs(jitter.interval - 33) < 1.5);
	}
	Watched counted; // 24 frames a second on 60 vblanks
	counted.grain = 1;
	counted.See({2}, 10);
	counted.See({3, 2, 3, 2, 3});
	CHECK(std::abs(counted.interval - 2.5) < 0.2);
	Watched fifty; // 52: now and then one more is no change
	fifty.grain = 1;
	fifty.See({1, 1, 1, 1, 1, 1, 2}, 3);
	for (int i = 0; i < 10; i++) {
		fifty.See({1, 1, 1, 1, 1, 1, 2});
		CHECK(fifty.interval > 0.99 && fifty.interval < 1.35);
	}
}
