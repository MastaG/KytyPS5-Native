#include "graphics/picture/memory/lentMemory.h"
#include "picture/check.h"

#include <atomic>
#include <chrono>
#include <thread>

using Picture::Memory::LentMemory;

namespace {
std::atomic<int>      g_gives {0}, g_takes {0};
std::atomic<uint64_t> g_given {0};
LentMemory::Ops Counting() {
	g_gives = g_takes = 0;
	g_given           = 0;
	return {[](uint64_t, uint64_t bytes) { g_gives++; g_given += bytes; return bytes; }, [](uint64_t, uint64_t) { g_takes++; return 7u; }};
}
template <class Done>
bool Soon(Done done) { // (a move runs on its own thread)
	for (int i = 0; i < 2000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}
constexpr uint64_t kA = 0x10000000, kB = 0x20000000, k16 = 16ull << 20;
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
	m.TakeSoon([] { return false; }); // nothing is away
	m.Give();
	CHECK(m.Away() && m.MiB() == 0 && g_gives == 2 && g_given == 3 * k16);
	m.Give();
	CHECK(g_gives == 2);
	m.TakeSoon([] { return true; }); // wanted elsewhere again meanwhile
	CHECK(Soon([&] { m.TakeSoon([] { return false; }); return !m.Away(); }));
	CHECK(g_takes == 2 && m.MiB() == 48);
	m.GiveSoon();
	CHECK(Soon([] { return g_gives == 4; }) && m.Away());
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
		return false;
	};
	for (int i = 0; i < 5; i++) m.TakeSoon(wait);
	CHECK(Soon([&] { return asked == 1; }) && m.Away() && g_takes == 0); // away until it is really back
	m.Give();
	CHECK(g_gives == 1);
	go = true;
	CHECK(Soon([&] { return !m.Away(); }) && asked == 1 && g_takes == 1);
}
