#include "graphics/picture/memory/pressure.h"
#include "picture/check.h"

#include <initializer_list>

using namespace Picture::Memory;

namespace {
SystemMemory Has(long available, double stall = 0) {
	return {.available = available, .swappable = 500, .stall = stall}; // (what could be swapped out is no help)
}
bool Any(Pressure& p, const SystemMemory& now, int checks) {
	bool any = false;
	for (int i = 0; i < checks; i++) any = p.TooMuch(now) || any;
	return any;
}
} // namespace

PICTURE_TEST(PressureLasts) { // the last MiB that is enough, and three seconds
	Pressure p;
	CHECK(!Any(p, Has(64), 100) && !Any(p, Has(63), 11) && !p.TooMuch(Has(64)));
	CHECK(!Any(p, Has(63), 11) && p.TooMuch(Has(63))); // a new row
	CHECK(!Any(p, Has(63), 11) && p.TooMuch(Has(63))); // after an answer the count starts again
	CHECK(!Any(p, Has(63), 11));
	p.Reset();
	CHECK(!Any(p, Has(63), 11) && p.TooMuch(Has(63)));
	CHECK(!Any(p, Has(-1, 90), 100)); // unknown says nothing
}

PICTURE_TEST(PressureThrashing) { // with room or without
	Pressure p;
	CHECK(!Any(p, Has(900, 40.1), 11) && !p.TooMuch(Has(900, 40.0))); // not above it
	CHECK(!Any(p, Has(900, 90), 4) && !Any(p, Has(50), 7) && p.TooMuch(Has(900, 90))); // one or the other, on end
}

// The upscaler's: it goes only when what frame generation gives back is not enough.
PICTURE_TEST(PressureSecond) {
	const auto until = [](SecondPressure& p, long available, bool first_holds, int most = 1000) { // checks until it is too much; 0: not
		for (int n = 1; n <= most; n++) {
			if (p.TooMuch(Has(available), first_holds)) return n;
		}
		return 0;
	};
	SecondPressure alone;
	CHECK(until(alone, 64, false) == 0 && until(alone, 63, false) == 12 && until(alone, 31, false) == 2);
	for (int i = 0; i < 100; i++) CHECK(!alone.TooMuch(Has(i % 2 == 0 ? 31 : 90), false)); // one look is a dip
	for (int i = 0; i < 100; i++) CHECK(!alone.TooMuch(Has(300, 95), i % 40 > 20)); // the memory is there: a stall that lasts is no reason, nor a wait for the first
	SecondPressure p;
	CHECK(until(p, 50, true, 14) == 0 && until(p, 70, false) == 0); // the first one has gone, and that was enough
	SecondPressure less;
	CHECK(until(less, 50, true, 14) == 0 && until(less, 50, false) == 12); // it was not: looked at anew, from the moment it had gone
	SecondPressure gone;
	CHECK(until(gone, 20, true, 4) == 0 && until(gone, 20, false) == 2);
	SecondPressure stuck;
	CHECK(until(stuck, 50, true) == 12 + SecondPressure::kForTheFirst); // it does not go
	SecondPressure dips; // frame generation does not have to go for these (KYTY_FRAMEGEN_MEMORY_GUARD=0: it never does)
	for (int i = 0; i < 1000; i++) CHECK(!dips.TooMuch(Has(i % 3 == 0 ? 20 : 90), true));
}

// Whether what fails now does so for lack of memory. `stalled_ms`: in which all waited for memory, since the machine's start.
PICTURE_TEST(PressureExplainsAFailure) {
	const auto has = [](long available, double stalled_ms) { return SystemMemory {.available = available, .stalled_ms = stalled_ms}; };
	const auto plays = [&](long available, double stall_a_look, bool asks = true) { // two seconds of a game with looks four times a second, then a failure at the last one
		LackOfMemory l(asks);
		double       at = 100, stalled = 5000;
		for (int i = 0; i < 8; i++) l.Look(has(500, stalled += 7), at += 0.25); // (3 % is usual)
		for (int i = 0; i < 8; i++) l.Look(has(available, stalled += stall_a_look), at += 0.25);
		return l.Lately(at);
	};
	CHECK(plays(40, 100));
	CHECK(!plays(40, 7) && !plays(40, 0)); // a dip that hurts nobody: who fails now has another reason
	CHECK(plays(40, 7, false) && plays(63, 0, false) && !plays(64, 100, false)); // KYTY_HLX_PATIENCE off: the dip alone
	CHECK(!plays(64, 100) && plays(63, 100)); // memory is there, whatever was waited for it: the wait itself is judged by common/standstill.h

	LackOfMemory l(true);
	l.Look(has(500, 1000), 100);
	l.Look(has(40, 1200), 100.25);
	l.Look(has(600, 1200), 100.5); // (what has died has given its memory back)
	CHECK(l.Lately(100.5) && l.Lately(101.25) && !l.Lately(101.3));
	l.Look(has(40, 1205), 200); // two looks close together: 5 ms are no stall, though they are all of the time between
	l.Look(has(40, 1210), 200.005);
	CHECK(!l.Lately(200.005));

	LackOfMemory first(true); // nobody knows what went before: the dip has to do, as with a kernel that does not say it
	CHECK(!first.Lately(0));
	first.Look(has(40, 1000), 100);
	CHECK(first.Lately(100));
	LackOfMemory old(true);
	for (double at = 100; at < 102; at += 0.25) old.Look(has(at < 101 ? 500 : 40, -1), at);
	CHECK(old.Lately(101.75));
}

PICTURE_TEST(PressureOnTheBoard) { // what was available a second apart, 2026-12-23
	Pressure   at_once;
	CHECK(!at_once.TooMuch(Has(32)) && at_once.TooMuch(Has(31))); // an area that loads
	const auto after = [](std::initializer_list<long> seconds) { // in how many it is too much; 0: not
		Pressure p;
		int      n = 0;
		for (const long available: seconds) {
			n++;
			if (Any(p, Has(available), 4)) return n;
		}
		return 0;
	};
	// PPSA10112, HLX FSR 4 at 4K. The first standstill, of 37 s, came after the last of these.
	CHECK(after({628, 53, 57, 56, 58, 63, 61, 55, 55, 55, 52, 55, 58, 61, 59, 61, 55, 57, 56, 57, 56}) == 4);
	// PPSA26344 at its edge, which ran on
	CHECK(after({79, 75, 39, 62, 82, 73, 76, 75, 44, 81, 47, 71, 72, 65, 41, 86, 73, 43, 70, 71, 49, 104, 74, 33, 112, 67, 42, 84}) == 0);
}
