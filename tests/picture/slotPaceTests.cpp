// Fixed 2x at a fixed refresh rate: which refresh each picture gets (slotPace.h).
#include "graphics/picture/framegen/gameHold.h"
#include "graphics/picture/framegen/heldTry.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/picture/framegen/slotPace.h"
#include "graphics/presentation/heldFlips.h"
#include "picture/check.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

using Picture::FrameGen::SlotPace;

namespace {
// A title's vblanks, `slots` refreshes of a display of `hz` apart, and flips at some of them.
struct Screen {
	double   hz    = 120;
	int      slots = 1;
	double   lead  = 0;
	SlotPace pace {};
	double   now   = 100;
	int64_t  start = 0, last = -1;

	void Vblank() {
		now += slots / hz;
		pace.Tick(now, slots, lead);
		if (start == 0) start = pace.Slot(now);
	}
	// Flips after `every` vblanks each, over and over; the refreshes from one picture to the next, as text, from the `skip`th pair on.
	std::string Row(std::initializer_list<int> every, int pairs, int skip = 60, double latency = 0) {
		std::string          row;
		std::vector<int64_t> at;
		for (int i = 0; i < pairs; i++) {
			for (int v = every.begin()[static_cast<size_t>(i) % every.size()]; v > 0; v--) Vblank();
			const auto pair = pace.Flip(now, last);
			CHECK(pair.real > last && pair.generated < pair.real && pair.real >= pace.Slot(now) && (pair.generated == SlotPace::kNone || pair.generated > last));
			last = pair.real;
			if (latency > 0) pace.Done(latency);
			if (i < skip) continue;
			if (pair.generated != SlotPace::kNone) at.push_back(pair.generated);
			at.push_back(pair.real);
		}
		for (size_t i = 1; i < at.size(); i++) row += std::to_string(at[i] - at[i - 1]);
		return row;
	}
};
} // namespace

PICTURE_TEST(SlotPaceEvenRates) {
	CHECK((Screen {.hz = 60}.Row({2}, 66) == "11111111111"));              // 30 frames at 60 Hz
	CHECK((Screen {.hz = 120, .slots = 2}.Row({2}, 66) == "22222222222")); // ... at 120 Hz, at every second vblank of a title that has 60
	CHECK((Screen {.hz = 120}.Row({4}, 66) == "22222222222"));             // ... and of one that has 120
	CHECK((Screen {.hz = 120, .slots = 2}.Row({1}, 66) == "11111111111")); // 60 at 120 Hz
	const std::string forty = Screen {.hz = 120}.Row({3}, 66);
	CHECK(forty == "12121212121" || forty == "21212121212");
}

PICTURE_TEST(SlotPaceShowsTheFlipAtOnce) { // a steady game waits for nothing: its generated picture has the refresh of the flip
	Screen s {.hz = 60};
	s.Row({2}, 40);
	s.Vblank();
	s.Vblank();
	CHECK(s.pace.Flip(s.now, s.last).generated == s.pace.Slot(s.now));
}

PICTURE_TEST(SlotPaceNoRoomForBoth) { // every real frame is shown; generated ones are what is left out
	CHECK((Screen {.hz = 60}.Row({1}, 70) == "111111111")); // 60 frames at 60 Hz: ten real ones, no other
	Screen            s {.hz = 60};
	const std::string row = s.Row({1, 2}, 80); // 40 at 60: a generated one in every second pair
	CHECK(row == std::string(29, '1'));
}

PICTURE_TEST(SlotPaceJitter) { // flips that come now early, now late, are shown at the same distance all the same
	for (const auto& every: {std::initializer_list<int> {2, 1, 2, 1}, {1, 1, 2, 1, 1, 1, 2}}) {
		Screen            s {.hz = 120, .slots = 2};
		const std::string row = s.Row(every, 160, 100);
		CHECK(row.find_first_not_of("12") == std::string::npos);
		CHECK(row.find("22") == std::string::npos);
		s.Row({2}, 200); // steady again: what the jitter cost is given back, a flip is shown at once
		s.Vblank();
		s.Vblank();
		CHECK(s.pace.Flip(s.now, s.last).generated == s.pace.Slot(s.now));
	}
}

PICTURE_TEST(SlotPaceGeneratedLate) { // one that the GPU has too late for the flip's refresh, and everything behind it, goes a refresh later
	for (const double latency: {0.003, 0.0055, 0.014}) {
		Screen s {.hz = 120, .slots = 2, .lead = 0.0065};
		CHECK(s.Row({2}, 66, 60, latency) == "22222222222");
		s.Vblank();
		s.Vblank();
		const int64_t late = s.pace.Flip(s.now, s.last).generated - s.pace.Slot(s.now);
		CHECK(late == (latency < 0.004 ? 0 : latency < 0.012 ? 1 : 2));
	}
	Screen s {.hz = 60, .lead = 0.012};
	s.Row({2}, 66, 60, 0.0055);
	const auto late = [&] {
		s.Vblank();
		s.Vblank();
		const auto pair = s.pace.Flip(s.now, s.last);
		s.last          = pair.real;
		return pair.generated - s.pace.Slot(s.now);
	};
	CHECK(late() == 0);
	s.pace.Done(0.02); // once
	CHECK(late() == 0);
	s.pace.Done(0.5); // a hang
	s.pace.Done(-1);
	CHECK(late() == 0);
	s.pace.Done(0.02);
	CHECK(late() == 1);
	for (int i = 0; i < 40; i++) s.pace.Done(0.0055);
	late(); // (the refresh of this flip was taken already)
	CHECK(late() == 0);
}

PICTURE_TEST(SlotPaceClock) {
	SlotPace p;
	p.Tick(100, 2, 0);
	CHECK(p.In(p.Slot(100) + 1, 100) == std::numeric_limits<double>::infinity()); // how long a refresh is, it does not know yet
	for (int i = 1; i <= 60; i++) p.Tick(100 + i / 60.0, 2, 0);
	const double  now  = 101;
	const int64_t slot = p.Slot(now);
	CHECK(std::abs(p.Period() - 1.0 / 120) < 1e-9 && p.Slot(now + 0.0082) == slot + 1 && p.Slot(now + 0.0079) == slot);
	CHECK(std::abs(p.In(slot + 1, now) - 1.0 / 120) < 1e-9 && p.In(slot, now) == 0 && p.In(slot - 5, now) == 0);
	CHECK(p.Slot(now + 1) == slot + 2);        // a vblank that comes late does not make it run on
	p.Tick(now + 1, 1, 0);                     // another display: another unit, the count goes on
	CHECK(p.Slot(now + 1) == slot + 2 && p.Period() == 0);
	const auto first = p.Flip(now + 1, slot + 9); // behind what is waiting still
	CHECK(first.generated == slot + 10 && first.real == slot + 11);
}

// 60 vblanks a second beside a display of 144 Hz: the slots begin 6 ms before each of the display's vblanks, wherever the title's lie.
PICTURE_TEST(SlotPaceBesideTheDisplay) {
	constexpr double kRefresh = 1.0 / 144, kPeriod = 1.0 / 60;
	SlotPace         p;
	const auto       tick = [&](double now) {
		const double since = std::fmod(now - 100, kRefresh); // (the display has a vblank at 100)
		p.Tick(now, kPeriod / kRefresh, kRefresh - since, kRefresh);
	};
	double  now  = 100.0005;
	int64_t last = -1;
	for (int i = 0; i < 300; i++, now += kPeriod) {
		tick(now);
		const int64_t on = p.Slot(now);
		CHECK(p.In(on, now) == 0);
		const double next = now + p.In(on + 1, now), before = kRefresh - std::fmod(next - 100, kRefresh);
		CHECK(next > now && next <= now + 1.06 * kRefresh && std::abs(before - 0.006) < 1e-6);
		CHECK(last < 0 || on - last == 2 || on - last == 3);
		last = on;
	}
	CHECK(p.Slots() > 2.39 && p.Slots() < 2.41 && std::abs(p.Period() - kRefresh) < 1e-9);
	p.Tick(now, 2, 0.004); // another display, which the title's vblanks follow: counted from them again, and never back
	CHECK(p.Slot(now) >= last && p.Slots() == 2 && p.Period() == 0);
}

PICTURE_TEST(RoomForTwoPictures) {
	using Picture::FrameGen::RoomForTwo;
	const auto run = [](RoomForTwo& r, double interval, double shortest, bool follows, int flips) {
		bool room = r.Room();
		for (int i = 0; i < flips; i++) room = r.Flip(interval, shortest, follows);
		return room;
	};
	for (const double hz: {60.0, 120.0}) {
		RoomForTwo vrr, fixed;
		CHECK(run(vrr, 2 / hz, 1 / hz, true, 100) && run(vrr, 1.92 / hz, 1 / hz, true, 100)); // half the rate, and a little more
		CHECK(run(vrr, 1.8 / hz, 1 / hz, true, 29) && !run(vrr, 1.8 / hz, 1 / hz, true, 1));  // not at once
		CHECK(!run(vrr, 1.92 / hz, 1 / hz, true, 100) && !run(vrr, 3 / hz, 1 / hz, true, 29) && run(vrr, 3 / hz, 1 / hz, true, 1));
		CHECK(run(fixed, 1.15 / hz, 1 / hz, false, 100) && !run(fixed, 1.0 / hz, 1 / hz, false, 30) && !run(fixed, 1.15 / hz, 1 / hz, false, 100));
		CHECK(run(fixed, 1.25 / hz, 1 / hz, false, 30));
	}
	RoomForTwo unknown;
	CHECK(run(unknown, 0, 0.0083, true, 100) && run(unknown, 0.001, 0, true, 100)); // nothing is known: it tries
	RoomForTwo mixed;
	for (int i = 0; i < 200; i++) CHECK(run(mixed, i % 10 == 0 ? 0.03 : 0.009, 0.0083, true, 1)); // never thirty in a row
}

PICTURE_TEST(GameHeldAtHalf) {
	using Picture::FrameGen::GameHold;
	using Does = GameHold::Does;
	constexpr double kShortest = 1.0 / 60;
	double     now  = 100;
	const auto play = [&](GameHold& h, double own, double work, double seconds) { // `own`: how long its frames take by themselves
		Does does = Does::Makes;
		for (const double end = now + seconds; now < end;) {
			const double held = h.Frame(kShortest), interval = std::max(own, held);
			now += interval;
			does = h.Flip(now, kShortest, work);
			does == Does::Makes ? h.Made() : h.None();
		}
		return does;
	};
	{ // the player's rule: 40 of a limit of 60 is held at half, 25 is not slowed, 60 keeps its own
		GameHold a, b, c;
		CHECK(play(a, 0.025, 0.025, 2) == Does::Makes && std::abs(a.Frame(kShortest) - 1.0 / 30) < 1e-12);
		CHECK(play(b, 0.040, 0.040, 2) == Does::Makes && b.Frame(kShortest) < 0.040);
		CHECK(play(c, kShortest, 0.012, 2) == Does::Idle && c.Frame(kShortest) == 0);
		CHECK(play(c, 1.15 * kShortest, 0.019, 60) == Does::Idle && play(c, 1.25 * kShortest, 0.021, 1.5) == Does::Makes); // what lies between changes nothing
		CHECK(play(a, 0.025, 0.025, 600) == Does::Makes); // nothing to see
	}
	{ // held, and let go to see: after 10 s, and after ever longer while it falls short; once it does not, it stays
		GameHold h;
		CHECK(play(h, 0.021, 0.021, 9) == Does::Makes);
		int  tries = 0;
		Does was   = Does::Makes;
		for (int i = 0; i < 6000; i++) {
			const Does does = play(h, 0.021, 0.021, 0.1);
			CHECK(does != Does::Idle); // (a look that finds nothing is not told)
			tries += does == Does::Looks && was == Does::Makes ? 1 : 0;
			was = does;
		}
		CHECK(tries >= 4 && tries <= 8); // in ten minutes
		(void)play(h, 0.015, 0.015, GameHold::kLongestWait + 5);
		for (int i = 0; i < 100; i++) CHECK(play(h, kShortest, 0.015, 0.1) == Does::Idle);
	}
	{ // far too slow by the GPU's work, or that is not known: let go once in minutes, and ever less often. It is seen at once where the work gets less
		for (const double work: {0.025, 0.0}) {
			GameHold h;
			int      tries = 0;
			Does     was   = Does::Makes;
			for (int i = 0; i < 18000; i++) { // half an hour
				const Does does = play(h, 0.025, work, 0.1);
				CHECK(does != Does::Idle && (tries > 0 || i > 1500 || does == Does::Makes));
				tries += does == Does::Looks && was == Does::Makes ? 1 : 0;
				was = does;
			}
			CHECK(tries >= 3 && tries <= 4); // after 160 s, 320 s, 640 s
			CHECK(play(h, kShortest, 0.012, 15) == Does::Idle);
		}
	}
	GameHold h; // another limit is seen anew; too low a one holds nothing; no picture for a second neither
	(void)play(h, 0.025, 0.025, 2);
	CHECK(h.Flip(now, 1.0 / 120, 0.025) == Does::Makes && h.Frame(1.0 / 120) == 0);
	CHECK(GameHold::Fits(1.0 / 40) && !GameHold::Fits(1.0 / 39));
	GameHold none;
	(void)play(none, 0.025, 0.025, 2);
	for (int i = 0; i < 29; i++) none.None();
	CHECK(none.Frame(kShortest) > 0);
	none.None();
	CHECK(none.Frame(kShortest) == 0);
}

PICTURE_TEST(GameSlowerThanTheHoldIsNotLetGo) {
	using Picture::FrameGen::GameHold;
	using Does = GameHold::Does;
	constexpr double kShortest = 1.0 / 100;
	for (const double work: {0.038, 0.014, 0.0}) {
		GameHold h;
		double   now  = 100;
		int      n    = 0, without = 0, looks = 0;
		const auto play = [&](double own, double seconds) {
			for (const double end = now + seconds; now < end; n++) {
				now += std::max(own + (n % 2 == 0 ? 0.003 : -0.003), h.Frame(kShortest));
				const Does does = h.Flip(now, kShortest, work);
				does == Does::Makes ? h.Made() : h.None();
				without += does == Does::Makes ? 0 : 1;
				looks += does == Does::Looks ? 1 : 0;
			}
		};
		play(0.040, 3600);
		CHECK(without == 0 && h.Frame(kShortest) > 0);
		play(0.009, 15);
		CHECK(looks > 0 && h.Frame(kShortest) == 0);
	}
}

// A stutter is not a slow game. `Own`: how long the game's n-th frame takes by itself, in shortest frames; at a fixed rate the flips come at vblanks.
PICTURE_TEST(GameHeldForItsRateNotForAStutter) {
	using Picture::FrameGen::GameHold;
	struct Seen {
		double held = 0, longest = 0; // seconds: in all, and at a stretch
		int    looks = 0;
	};
	const auto play = [](double hz, bool fixed, double seconds, auto own) {
		GameHold     h;
		Seen         seen;
		const double shortest = 1 / hz;
		double       ready = 0, flip = 0, since = 0; // in shortest frames
		bool         looked = false;
		for (int n = 0; flip < seconds * hz; n++) {
			const double held = h.Frame(shortest) / shortest, before = flip, work = own(n, flip * shortest);
			ready = std::max(ready, flip - 1) + work; // (one finished frame can wait in line)
			flip  = std::max(ready, flip + std::max(held, 1.0));
			if (fixed) flip = std::ceil(flip - 0.05);
			const bool looks = h.Flip(100 + flip * shortest, shortest, 0.9 * std::min(work, 2.0) * shortest) == GameHold::Does::Looks;
			h.Frame(shortest) > 0 || !looks ? h.Made() : h.None();
			seen.looks += looks && !looked ? 1 : 0;
			looked = looks;
			seen.held += held > 0 ? (flip - before) * shortest : 0;
			since        = held > 0 ? since + (flip - before) * shortest : 0;
			seen.longest = std::max(seen.longest, since);
		}
		return seen;
	};
	for (const double hz: {60.0, 120.0}) {
		for (const bool fixed: {true, false}) {
			// It stays quiet: a game at the display's rate, with one gap, short or long; one every 8 s; a few slow frames together; and near its rate.
			for (const double gap: {0.110, 0.200, 2.0}) CHECK(play(hz, fixed, 60, [&](int n, double) { return n == 1000 ? gap * hz : 1.02; }).held == 0);
			CHECK(play(hz, fixed, 300, [&](int n, double) { return n % static_cast<int>(8 * hz) == 200 ? 0.2 * hz : 1.0; }).held == 0);
			CHECK(play(hz, fixed, 60, [](int n, double) { return n >= 1000 && n < 1010 ? 3.0 : 1.0; }).held == 0);
			CHECK(play(hz, fixed, 60, [](int, double) { return 60 / 55.0; }).held == 0);
			// It still holds: 48, 45, 40 and 30 of 60, by itself or with a stutter now and then (which does not end the hold either).
			for (const double of60: {48.0, 45.0, 40.0, 30.0}) {
				for (const int every: {1 << 30, 400}) {
					const Seen seen = play(hz, fixed, 300, [&](int n, double) { return n % every == every - 1 ? 0.2 * hz : 60 / of60; });
					CHECK(seen.held > 285 && seen.looks >= 1 && seen.looks <= 5);
				}
			}
			// One that swings between 60 and 45 of 60, 20 s each: held through the slow halves, and still let go to see.
			const Seen swings = play(hz, fixed, 400, [](int, double at) { return static_cast<int>(at / 20) % 2 == 0 ? 0.9 : 60 / 45.0; });
			CHECK(swings.held > 195 && swings.looks >= 2 && swings.longest <= GameHold::kLongestWait + 1);
			// Fast, then slow for good: held within 1.5 s, but for the looks.
			CHECK(play(hz, fixed, 200, [](int, double at) { return at < 50 ? 0.9 : 60 / 45.0; }).held > 140);
		}
	}
	// A stutter in the second in which a held game is let go to see does not hide that it has become fast enough.
	GameHold h;
	double   now  = 100;
	const auto flips = [&](double took, int n) {
		auto does = GameHold::Does::Makes;
		for (; n > 0; n--) {
			does = h.Flip(now += std::max(took, h.Frame(1.0 / 60)), 1.0 / 60, 0.014);
			does == GameHold::Does::Makes ? h.Made() : h.None();
		}
		return does;
	};
	CHECK(flips(0.022, 60) == GameHold::Does::Makes && h.Frame(1.0 / 60) > 0);
	while (flips(1.0 / 60, 1) != GameHold::Does::Looks) CHECK(now < 115);
	(void)flips(1.0 / 60, 10);
	(void)flips(0.250, 1);
	for (int i = 0; i < 600; i++) CHECK(flips(1.0 / 60, 1) != GameHold::Does::Makes);
}

PICTURE_TEST(HeldFlipsKeepTheirMean) {
	using Libs::VideoOut::HeldFlips;
	const auto flips = [](HeldFlips& h, uint64_t& at, double frame, int vblanks, int late = 1) { // `late`: only every so many vblanks has one ready
		int n = 0;
		for (int i = 0; i < vblanks; i++, at++) {
			if (at % static_cast<uint64_t>(late) != 0 || !h.Due(at, frame)) continue;
			h.Flipped(at, frame);
			n++;
		}
		return n;
	};
	for (const double frame: {0.0, 1.0, 1.01, 4.0 / 3, 5.0 / 3, 2.0, 2.4, 2.5, 4.0}) {
		HeldFlips h;
		uint64_t  at = 1000;
		CHECK(std::abs(flips(h, at, frame, 1200) - 1200 / std::max(frame, 1.0)) < 13);
		CHECK(flips(h, at, frame, 1200, 5) == 240); // a game that is slower anyway waits for nothing, and does not hurry after
		CHECK(std::abs(flips(h, at, frame, 1200) - 1200 / std::max(frame, 1.0)) < 13);
	}
	HeldFlips h; // the limit changes in play
	uint64_t  at = 0;
	CHECK(flips(h, at, 2, 600) == 300);
	CHECK(flips(h, at, 1, 600) == 600);
	CHECK(std::abs(flips(h, at, 3, 600) - 200) <= 1);
}

// 2x tries a slow program with the game held (heldTry.h). When the game was let go in between, frames from before are not asked.
PICTURE_TEST(HeldTryInterrupted) {
	using Picture::FrameGen::HeldTry;
	HeldTry  t;
	double   now   = 100;
	uint64_t count = 0;
	const auto flip = [&](int after = 1) { return now += 0.033, count += static_cast<uint64_t>(after), t.Flip(now, count, true, 0); };
	CHECK(flip() && t.Took(now, true, now) == HeldTry::Says::Nothing); // (it settles)
	CHECK(flip() && t.Took(now, true, now) == HeldTry::Says::Nothing);
	CHECK(flip(30) && t.Took(now, true, now) == HeldTry::Says::Nothing); // the hold's own look was between: it settles anew
	CHECK(flip() && t.Took(now, true, now) == HeldTry::Says::Nothing);
	const double early = now;
	CHECK(flip() && t.Took(early, true, now) == HeldTry::Says::Nothing);
	CHECK(t.Took(now, true, now) == HeldTry::Says::Nothing && flip() && t.Took(now, true, now) == HeldTry::Says::Fast);
	CHECK(!flip() && t.Waits(now)); // too slow again at once: not held, and no pictures before the next try
	now += HeldTry::kWait;
	CHECK(!t.Waits(now) && flip());
	flip(), flip();
	CHECK(t.Took(now, false, now) == HeldTry::Says::Nothing && t.Took(now, false, now) == HeldTry::Says::Slow && !flip());
	now += 2 * HeldTry::kWait - 0.2;
	CHECK(!flip()); // (twice as long)
	now += 0.2;
	CHECK(flip());
	t.Back(now);
	now += HeldTry::kGood;
	CHECK(flip() && !t.Waits(now)); // in time for long: as the first time
}

// A held game fills the GPU until its frames wait in line: a late picture says nothing before that, and one in time does.
PICTURE_TEST(HeldTryOfAFullGpu) {
	using Picture::FrameGen::HeldTry;
	constexpr double kFlip = 0.0333;
	for (const int full: {0, 3, 17}) { // so many flips
		HeldTry    t;
		double     now   = 100;
		uint64_t   count = 0;
		const auto flip  = [&](bool gpu_is_full) { return now += kFlip, t.Flip(now, ++count, true, gpu_is_full ? kFlip : 0.026); };
		CHECK(flip(true));
		for (int i = 0; i < full; i++) CHECK(flip(true) && t.Took(now, false, now) == HeldTry::Says::Nothing);
		int flips = 0;
		do {
			CHECK(flip(false) && ++flips < 5);
		} while (t.Took(now, false, now) == HeldTry::Says::Nothing);
		CHECK(!flip(true) && flips == (full == 0 ? 3 : 2));
		now += HeldTry::kWait;
		CHECK(flip(true) && flip(true) && flip(true) && t.Took(now, true, now) == HeldTry::Says::Nothing && flip(true) && t.Took(now, true, now) == HeldTry::Says::Fast);
	}
	HeldTry  t; // it does not get free: the end without an answer
	double   now   = 100;
	uint64_t count = 0;
	int      held  = 0;
	for (int i = 0; i < 100; i++) {
		now += kFlip;
		held += t.Flip(now, ++count, true, kFlip) ? 1 : 0;
		CHECK(t.Took(now, false, now) == HeldTry::Says::Nothing);
	}
	CHECK(held == HeldTry::kLongest);
	// Too slow again: the wait after 1, 6 and 11 s of pictures in time, after one of 4 s that was to be 8 the next time.
	for (const auto& [good, wait]: {std::pair {1.0, 8.0}, std::pair {6.0, 4.0}, std::pair {11.0, 0.0}}) {
		HeldTry    h;
		const auto next = [&](double sec) { return now += sec, h.Flip(now, ++count, true, 0); };
		const auto slow = [&] {
			CHECK(next(kFlip) && next(kFlip));
			CHECK(h.Took(now, false, now) == HeldTry::Says::Nothing && h.Took(now, false, now) == HeldTry::Says::Slow);
		};
		CHECK(next(kFlip));
		slow();
		CHECK(next(2.001));
		slow();
		CHECK(!next(3.9) && next(0.2));
		h.Back(now);
		if (wait == 0) {
			CHECK(next(good));
			continue;
		}
		CHECK(!next(good) && !next(wait - 0.1) && next(0.2));
	}
}

// Game frames that are slower than the held ones do not cost the program its try: a few end nothing, and many end it without a longer wait.
PICTURE_TEST(HeldTryOfASlowerGame) {
	using Picture::FrameGen::HeldTry;
	HeldTry    t;
	double     now   = 100;
	uint64_t   count = 0;
	const auto flip  = [&](bool helps) { return now += 0.036, t.Flip(now, ++count, helps, 0.026); };
	CHECK(!flip(false) && flip(true));
	for (int i = 1; i < HeldTry::kOut; i++) CHECK(flip(false));
	CHECK(flip(true) && t.Took(now, true, now) == HeldTry::Says::Nothing && t.Took(now, true, now) == HeldTry::Says::Fast);
	t = {};
	for (int times = 0; times < 4; times++) {
		CHECK(flip(true));
		for (int i = 1; i < HeldTry::kOut; i++) CHECK(flip(false));
		CHECK(!flip(false) && !flip(true));
		now += HeldTry::kWait;
	}
}

// A hiccup of a few late pictures says nothing of the program; most of the last nine do.
PICTURE_TEST(FewLatePicturesAreNotTooSlow) {
	Picture::FrameGen::RealFramePace p;
	(void)p.SetShortestFrame(1.0 / 60);
	double now = 100;
	for (int i = 0; i < 60; i++) p.Flip(now += 1.0 / 30, 0);
	const auto seen = [&](int pictures) { // in time, so they were shown
		for (int i = 0; i < pictures; i++) {
			p.Flip(now += 1.0 / 30, 0);
			p.Done(now + 0.016, false);
		}
	};
	for (int i = 0; i < 9; i++) p.Took(0.020);
	for (int late = 1; late <= 4; late++) {
		for (int times = 0; times < 5; times++) {
			for (int i = 0; i < late; i++) {
				p.Took(0.1);
				CHECK(!p.TooSlow(0) && p.Latency() < 0.021);
			}
			seen(9 - late);
			CHECK(!p.TooSlow(0));
		}
	}
	for (int i = 0; i < 5; i++) p.Took(0.1);
	CHECK(p.TooSlow(0));
	p.Learned(0.012); // (from a held try: whatever was before)
	for (int i = 0; i < 4; i++) p.Took(0.1);
	CHECK(!p.TooSlow(0));
	p.Another();
	p.Took(0.040); // (the first one is all that is known)
	CHECK(p.TooSlow(0));
	p.Another();
	p.Took(0.012), p.Took(0.012), p.Took(0.1);
	CHECK(!p.TooSlow(0));
}
