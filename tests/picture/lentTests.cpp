#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/lentMemory.h"
#include "picture/check.h"

#include <atomic>
#include <chrono>
#include <thread>

using Picture::Memory::LentMemory;
using Wish = LentMemory::Wish;

namespace {
constexpr uint64_t kA = 0x10000000, kB = 0x20000000, k16 = 16ull << 20;

std::atomic<int>      g_gives {0}, g_takes {0};
std::atomic<bool>     g_short {false}; // the system has room for the first range only
std::atomic<uint64_t> g_given {0};
LentMemory::Ops Counting() {
	g_gives = g_takes = 0;
	g_given = 0;
	g_short = false;
	return {[](uint64_t, uint64_t bytes) { g_gives++; g_given += bytes; return bytes; },
	        [](uint64_t va, uint64_t) { g_takes++; return LentMemory::Ops::Taken {7, va == kA || !g_short}; }};
}
template <class Done>
bool Soon(Done done, int ms = 6000) { // (a move runs on its own thread)
	for (int i = 0; i < ms && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}
} // namespace

PICTURE_TEST(LentNothingBeforeItIsLocated) {
	LentMemory m(Counting());
	m.Give();
	m.GiveSoon();
	CHECK(!m.Located() && m.MiB() == 0 && !m.Away() && g_gives == 0);
	m.SetRanges({});
	m.Give();
	CHECK(m.Located() && !m.Away() && g_gives == 0); // located, and empty: this game has none to give
}

PICTURE_TEST(LentThereAndBack) {
	LentMemory m(Counting());
	m.SetRanges({{kA, kA + k16}, {kB, kB + 2 * k16}});
	m.SetRanges({{kA, kA + 1}}); // the first answer stands
	CHECK(m.MiB() == 48);
	m.TakeSoon([] { return Wish::Back; }); // nothing is away
	m.Give();
	CHECK(m.Away() && m.MiB() == 0 && m.WholeMiB() == 48 && g_gives == 2 && g_given == 3 * k16);
	m.Give();
	CHECK(g_gives == 2);
	m.TakeSoon([] { return Wish::Unused; }); // wanted elsewhere again meanwhile
	CHECK(Soon([&] { m.TakeSoon([] { return Wish::Back; }); return !m.Away(); }));
	CHECK(g_takes == 2 && m.MiB() == 48);
	m.GiveSoon();
	CHECK(Soon([] { return g_gives == 4; }) && m.Away());
}

PICTURE_TEST(LentInWholeBlocks) { // 253 MiB of the game's, of which 14 blocks of 16 can go (PPSA26344): that is what comes, and what it needs again
	LentMemory m({.give = [](uint64_t, uint64_t) { return 14 * k16; }, .take = [](uint64_t, uint64_t) { return LentMemory::Ops::Taken {14, true}; }});
	m.SetRanges({{kA, kA + (253ull << 20)}});
	CHECK(m.MiB() == 253);
	m.Give();
	CHECK(m.MiB() == 0 && m.WholeMiB() == 224);
	CHECK(Soon([&] { m.TakeSoon([] { return Wish::Back; }); return !m.Away(); }) && m.MiB() == 224);
}

PICTURE_TEST(LentOneMoveAtATime) {
	LentMemory        m(Counting());
	std::atomic<bool> go {false};
	std::atomic<int>  asked {0};
	m.SetRanges({{kA, kA + k16}});
	m.Give();
	const auto wait = [&] {
		asked++;
		while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return Wish::Back;
	};
	for (int i = 0; i < 5; i++) m.TakeSoon(wait);
	CHECK(Soon([&] { return asked == 1; }) && m.Away() && g_takes == 0); // away until it is really back
	m.Give();
	CHECK(g_gives == 1);
	go = true;
	CHECK(Soon([&] { return !m.Away(); }) && asked == 1 && g_takes == 1);
}

namespace {
std::atomic<double> g_now {100};
std::atomic<int>    g_failures {0}; // a move that has failed looks at the clock when it has given all back
thread_local bool   t_test = false;
struct OwnClock {
	OwnClock() {
		t_test = true;
		Picture::MonoSetSource([] {
			const double now = g_now;
			if (!t_test) g_failures++;
			return now;
		});
	}
	~OwnClock() { Picture::MonoSetSource(nullptr); }
};
} // namespace
// Whoever wants it back has found no room for it: nothing is tried, and he is asked again later, not at every frame.
PICTURE_TEST(LentWithoutRoom) {
	const OwnClock   clock;
	LentMemory       m(Counting());
	std::atomic<int> asked {0};
	m.SetRanges({{kA, kA + k16}});
	CHECK(m.WholeMiB() == 16);
	m.Give();
	const int  failures = g_failures;
	const auto none     = [&] { asked++; return Wish::NoRoom; };
	m.TakeSoon(none);
	CHECK(Soon([&] { return m.Short() && g_failures == failures + 1; }) && m.Away() && g_takes == 0);
	for (int i = 0; i < 50; i++) m.TakeSoon(none);
	CHECK(!Soon([&] { return asked > 1; }, 50));
	g_now = g_now + LentMemory::kRetrySeconds + 0.1;
	CHECK(Soon([&] { m.TakeSoon([] { return Wish::Back; }); return !m.Away(); }) && !m.Short() && g_takes == 1);
}
PICTURE_TEST(LentAllOfItOrNothing) {
	const OwnClock clock;
	LentMemory     m(Counting());
	const auto     tries = [&](int ms = 6000) { // (asked at every frame)
		const int before = g_takes;
		return Soon([&] { m.TakeSoon([] { return Wish::Back; }); return g_takes >= before + 2; }, ms);
	};
	m.SetRanges({{kA, kA + k16}, {kB, kB + 2 * k16}});
	m.Give();
	CHECK(!m.Short());
	const int  before   = g_failures;
	int        failures = 0;
	const auto fails    = [&](double pause) { // and is tried again after this time, not before
		g_short = true;
		CHECK(tries());
		failures++;
		CHECK(Soon([&] { return g_failures == before + failures; }) && Soon([&] { return m.Short(); }) && m.Away() && m.MiB() == 0);
		g_now = g_now + pause - 0.1;
		CHECK(!tries(50));
		g_now = g_now + 0.2;
	};
	for (const double pause: {2.0, 4.0, 8.0, 16.0, 16.0}) fails(pause);
	CHECK(g_takes == 10 && g_gives == 12); // what came has gone again each time
	g_short = false;
	CHECK(tries() && Soon([&] { return !m.Away(); }) && !m.Short() && m.MiB() == 48);
	m.Give();
	fails(2); // anew
	g_short = false;
	CHECK(tries() && Soon([&] { return !m.Away(); })); // (`m` has to outlive the last move)
}
