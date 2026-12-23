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
