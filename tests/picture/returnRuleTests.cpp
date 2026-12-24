// The upscaler's way back to its memory (memory/returnRule.h), over series of what is available, four looks a second. Frame generation's is in pauseRuleTests.cpp.
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/returnRule.h"
#include "graphics/picture/memory/room.h"
#include "picture/check.h"

#include <algorithm>
#include <functional>
#include <map>
#include <utility>
#include <vector>

using namespace Picture::Memory;
using Wait = ReturnRule::Wait;

namespace {
constexpr auto kPace   = ReturnRule::kUpscaler;
constexpr long kNeed   = 351; // PPSA03671 with HLX DLSS
constexpr long kEnough = kNeed + kKeepMiB + 64;

SystemMemory Has(long available, double stall = 0) {
	return {.available = available, .stall = stall};
}
// A game and its upscaler: what would be available without the one, second by second; and when the other started and was lost.
struct Play {
	std::vector<double> starts, ends; // s
	double              runs = 0;     // s in all

	Play(const std::function<long(double)>& available, double seconds) {
		ReturnRule     back(kPace);
		SecondPressure pressure;
		bool           up = true;
		for (int i = 0; i < static_cast<int>(seconds * ReturnRule::kChecksASec); i++) {
			const double now = i / ReturnRule::kChecksASec;
			const long   is  = available(now);
			if (up) {
				runs += 1 / ReturnRule::kChecksASec;
				back.Runs();
				if (!pressure.TooMuch(Has(is - kNeed), false)) continue;
				up = false;
				back.Lost(kNeed);
				ends.push_back(now);
			} else if (back.StillWaits(Has(is), kNeed) == Wait::None) {
				up       = true;
				pressure = {};
				starts.push_back(now);
			}
		}
	}
};
} // namespace

PICTURE_TEST(ReturnRoomForWhatItTook) { // the margin on top, all of it on end, and what a start gives back counts
	ReturnRule r(kPace);
	CHECK(r.StillWaits(Has(kEnough - 1), kNeed) == Wait::Memory && r.StillWaits(Has(kEnough - 100), kNeed, 99) == Wait::Memory);
	for (int i = 1; i < kPace.calm; i++) CHECK(r.StillWaits(Has(kEnough - 100), kNeed, 100) == Wait::Settling && r.ChecksLeft() == kPace.calm - i);
	CHECK(r.StillWaits(Has(kEnough, 1.0), kNeed) == Wait::Pressure);
	for (int i = 1; i < kPace.calm; i++) CHECK(r.StillWaits(Has(kEnough, 0.9), kNeed) == Wait::Settling);
	CHECK(r.StillWaits(Has(kEnough), kNeed) == Wait::None);
	SystemMemory full = Has(5000);
	full.gpu          = 14336 - kKeepGpuMiB - kPace.margin_mib - kNeed + 1;
	full.gpu_limit    = 14336;
	CHECK(r.StillWaits(full, kNeed) == Wait::GpuWindow && r.StillWaits(full, kNeed, 1) == Wait::Settling);
	CHECK(kEnough - kNeed >= 127); // what the starts had left that ran well (room.h)
}

PICTURE_TEST(ReturnAfterALoad) { // a save is loaded a minute into the game: 36 MiB for eight seconds, then more is free than before
	const Play p([](double t) { return t >= 60 && t < 68 ? kNeed + 36 : kNeed + 300; }, 3600);
	CHECK(p.ends.size() == 1 && p.ends[0] >= 62.5 && p.ends[0] <= 63);  // (by pressure.h; a frame that is late ends it sooner)
	CHECK(p.starts.size() == 1 && p.starts[0] >= 77.5 && p.starts[0] <= 78.5); // 10 s after the load: it had run for less than five minutes
	const Play later([](double t) { return t >= 600 && t < 608 ? kNeed + 36 : kNeed + 300; }, 3600);
	CHECK(later.starts.size() == 1 && later.starts[0] >= 612.5 && later.starts[0] <= 613.5); // and 5 s after one that comes later
	const Play grown([](double t) { return t < 60 ? kNeed + 300 : 415l; }, 3600);
	CHECK(grown.ends.empty()); // 64 beside it are enough to stay,
	const Play tight([](double t) { return t < 60 ? kNeed + 300 : t < 68 ? kNeed + 36 : 415l; }, 3600);
	CHECK(tight.ends.size() == 1 && tight.starts.empty()); // and too little to come back
}

PICTURE_TEST(ReturnTightForGood) { // there is room as long as it is not there, and each run is lost after three seconds
	bool       up = false;
	double     started = 0;
	ReturnRule r(kPace);
	r.Lost(kNeed);
	std::vector<double> starts;
	for (double now = 0; now < 3 * 3600; now += 0.25) {
		if (up) {
			r.Runs();
			if (now - started < 3) continue;
			up = false;
			r.Lost(kNeed);
		} else if (r.StillWaits(Has(kEnough), kNeed) == Wait::None) {
			up = true;
			starts.push_back(started = now);
		}
	}
	const auto until = [&](double end) {
		int n = 0;
		for (const double s: starts) n += s < end ? 1 : 0;
		return n;
	};
	CHECK(until(60) == 2 && until(600) == 5 && until(3600) == 10 && until(7200) - until(3600) <= 6 && until(10800) - until(7200) <= 6);
	for (size_t i = 7; i < starts.size(); i++) CHECK(starts[i] - starts[i - 1] >= 640 && starts[i] - starts[i - 1] < 645);
}

namespace {
constexpr int kHour = static_cast<int>(3600 * ReturnRule::kChecksASec); // checks
void RunsFor(ReturnRule& r, int checks) {
	for (int i = 0; i < checks; i++) r.Runs();
	r.Lost(kNeed);
}
int Waits(ReturnRule& r, long need = kNeed) { // checks with room to spare, until it may
	int n = 1;
	while (r.StillWaits(Has(5000), need) != Wait::None) CHECK(++n < 10000);
	return n;
}
} // namespace

// A title that alternates: each run is lost at the moment at which it counts as one that has lasted, then so many are lost after three seconds, and so on, for an hour.
PICTURE_TEST(ReturnRoomyAndTight) {
	for (int tight = 0; tight <= 8; tight++) {
		ReturnRule r(kPace);
		r.Lost(kNeed);
		int starts = 0;
		for (int now = 0; (now += Waits(r)) < kHour; starts++) {
			const int runs = starts % (tight + 1) == 0 ? kPace.long_run : 12;
			RunsFor(r, runs);
			now += runs;
		}
		CHECK(starts >= 8 && starts <= 12);
	}
}

// Whatever the order: of all runs that are lost at once, or after one to six times as long as makes one count.
PICTURE_TEST(ReturnWorstHour) {
	std::map<std::pair<double, int>, int> known; // the most starts that can still come, by the wait and the time
	const std::function<int(const ReturnRule&, int)> most = [&](const ReturnRule& lost, int now) {
		const std::pair key {lost.CalmSec(), now};
		if (const auto it = known.find(key); it != known.end()) return it->second;
		ReturnRule waits = lost;
		int        best  = 0;
		if (const int starts = now + Waits(waits); starts < kHour) {
			for (int longs = 0; longs <= 6; longs++) {
				const int runs = longs == 0 ? 1 : longs * kPace.long_run;
				ReturnRule next = waits;
				RunsFor(next, runs);
				best = std::max(best, 1 + most(next, starts + runs));
			}
		}
		return known[key] = best;
	};
	ReturnRule lasted(kPace);
	RunsFor(lasted, kPace.long_run); // (the shortest wait)
	CHECK(lasted.CalmSec() == 5 && most(lasted, 0) == 16);
}

// What the wait does with one run after another.
PICTURE_TEST(ReturnWaitIsHalvedByTime) {
	ReturnRule r(kPace);
	for (const double sec: {10, 20, 40, 80, 160, 320, 640, 640}) {
		RunsFor(r, 12);
		CHECK(r.CalmSec() == sec);
	}
	RunsFor(r, kPace.long_run - 1);
	CHECK(r.CalmSec() == 640);
	for (const auto& [longs, sec]: {std::pair {1, 640}, {2, 320}, {4, 40}, {1, 40}, {60, 5}, {1, 5}}) {
		RunsFor(r, longs * kPace.long_run + 100);
		CHECK(r.CalmSec() == sec);
	}
}

PICTURE_TEST(ReturnRoomComesAndGoes) { // nothing starts on room that does not stay
	for (const double period: {1.0, 3.0, 9.0}) {
		const Play p([period](double t) { return t < 5 ? kNeed + 30 : static_cast<long>(t / period) % 2 == 0 ? kEnough + 500 : kEnough - 1; }, 3600);
		CHECK(p.ends.size() == 1 && p.starts.empty());
	}
	const Play slow([](double t) { return static_cast<long>(t / 30) % 2 == 0 ? kNeed + 20 : kEnough + 500; }, 3600); // half a minute each
	CHECK(slow.starts.size() <= 2 && slow.ends.size() <= 3); // (then the room does not stay for long enough)
}

PICTURE_TEST(ReturnForLess) { // the player takes a smaller picture: that has not been tried. A size that goes up and down gains nothing by it
	ReturnRule r(kPace);
	const auto waits = [&r](long need) {
		int n = 1;
		while (r.StillWaits(Has(5000), need) != Wait::None) CHECK(++n < 10000);
		return n;
	};
	for (int i = 0; i < 5; i++) r.Lost(500);
	for (int i = 0; i < 100; i++) CHECK(r.StillWaits(Has(5000), 500) == Wait::Settling);
	CHECK(waits(400) == 1); // (there has been room for 25 s)
	r.Lost(400);
	CHECK(waits(500) == kPace.calm * 2);
	r.Lost(500);
	CHECK(waits(400) == kPace.calm * 4);
}

// A run has lasted with more than all that were lost before: what is less than that has not been tried since, though it was lost once.
PICTURE_TEST(ReturnForLessAfterOneThatLasted) {
	ReturnRule r(kPace);
	for (int i = 0; i < 5; i++) r.Lost(400);
	CHECK(Waits(r, 400) == kPace.calm * 32);
	for (int i = 0; i < kPace.long_run; i++) r.Runs();
	r.Lost(500);
	CHECK(r.StillWaits(Has(5000), 500) == Wait::Settling && r.CalmSec() == 160);
	CHECK(r.StillWaits(Has(5000), 400) == Wait::Settling && r.CalmSec() == 5);
}
