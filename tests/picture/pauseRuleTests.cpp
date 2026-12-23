#include "graphics/picture/memory/pauseRule.h"
#include "picture/check.h"

#include <cstring>
#include <random>

using namespace Picture::Memory;
using Step = PauseRule::Step;
using Wait = PauseRule::Wait;

namespace {
SystemMemory Has(long headroom, double stall = 0) {
	SystemMemory m;
	m.available = headroom < 0 ? -1 : headroom / 2; // (half free, half other programs': only the sum counts)
	m.swappable = headroom < 0 ? 500 : headroom - headroom / 2;
	m.stall     = stall;
	return m;
}
bool Is(const PauseRule::Answer& a, Step step, Wait wait = Wait::None, bool new_reason = false) {
	return a.step == step && a.wait == wait && a.new_reason == new_reason;
}

// The rule as FgMemoryTick, FrameGenGuard::ResumeWait and SetFrameGen of nativeUpscaler.cpp have it, line for line; what they say becomes `Answer`.
struct Before {
	int  low = 0, high = 0, stalled = 0;
	Wait last_wait   = Wait::None;
	bool g_fg_paused = false;

	static Wait ResumeWait(bool upscaler_starting, long headroom, double stall, long minimum_memory, double maximum_stall, int required_checks,
	                       int& healthy_checks) {
		Wait reason = Wait::None;
		if (upscaler_starting) reason = Wait::Upscaler;
		else if (headroom < minimum_memory) reason = Wait::Memory;
		else if (stall >= maximum_stall) reason = Wait::Pressure;
		if (reason != Wait::None) {
			healthy_checks = 0;
			return reason;
		}
		return ++healthy_checks >= required_checks ? Wait::None : Wait::Settling;
	}
	PauseRule::Answer Tick(bool on, bool hlx_starting, const SystemMemory& ms) {
		if (!on) {
			low = high = 0;
			last_wait = Wait::None;
			return {};
		}
		if (ms.Headroom() < 0) return {};
		if (hlx_starting) g_fg_paused = true;
		PauseRule::Answer said;
		if (!g_fg_paused) {
			stalled           = ms.stall > 40.0 ? stalled + 1 : 0;
			const bool memory = ms.Headroom() < 64 || stalled >= 8;
			if (memory) {
				low = high = 0;
				g_fg_paused = true;
				said        = {Step::Pauses};
			}
		} else {
			const auto wait = ResumeWait(hlx_starting, ms.Headroom(), ms.stall, 320, 1.0, 20, high);
			if (wait == Wait::None) {
				low = high = 0;
				g_fg_paused = false;
				said        = {Step::Resumes};
			} else {
				said = {Step::Waits, wait, wait != last_wait};
			}
			last_wait = wait;
		}
		return said;
	}
	bool SetFrameGen(bool on, const SystemMemory& ms) {
		const bool memory = ms.Headroom() >= 0 && ms.Headroom() < 320;
		return g_fg_paused = on && memory;
	}
};
} // namespace

// The same readings to both: around every threshold, each held for a while (20 calm checks in a row must happen by chance).
PICTURE_TEST(PauseRuleAsBefore) {
	constexpr long   kHeadroom[] = {-1, 0, 63, 64, 65, 319, 320, 321, 900, 900, 900};
	constexpr double kStall[]    = {0, 0, 0, 0.99, 1.0, 1.01, 39.9, 40.0, 40.1, 95};
	std::mt19937     rng(1);
	const auto       below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
	Before           before;
	PauseRule        now;
	int              seen[4] {};
	for (int round = 0; round < 200000; round++) {
		const SystemMemory m        = Has(kHeadroom[below(std::size(kHeadroom))], kStall[below(std::size(kStall))]);
		const unsigned     what     = below(20);
		const bool         starting = what == 0;
		if (what == 1) {
			const bool on = below(3) != 0;
			CHECK(before.SetFrameGen(on, m) == now.Chosen(on, m));
		} else if (what == 2) {
			before.Tick(false, false, m);
			now.NotChecked();
		} else {
			for (unsigned held = below(24) + 1; held != 0; held--) {
				const auto a = before.Tick(true, starting, m), b = now.Check(starting, m);
				CHECK(Is(b, a.step, a.wait, a.new_reason));
				seen[static_cast<int>(b.step)]++;
			}
		}
		CHECK(before.g_fg_paused == now.Paused());
	}
	CHECK(seen[0] > 1000 && seen[1] > 1000 && seen[2] > 1000 && seen[3] > 1000); // (every answer was compared)
}

PICTURE_TEST(PauseRuleMemoryShort) {
	PauseRule r;
	CHECK(!r.Paused());
	CHECK(Is(r.Check(false, Has(64)), Step::Same) && !r.Paused()); // the last MiB that is enough
	CHECK(Is(r.Check(false, Has(63)), Step::Pauses) && r.Paused());
	CHECK(Is(r.Check(false, Has(319)), Step::Waits, Wait::Memory, true)); // its own memory back is not enough to resume
	CHECK(Is(r.Check(false, Has(319)), Step::Waits, Wait::Memory, false)); // said once
	for (int i = 0; i < 19; i++) CHECK(Is(r.Check(false, Has(320, 0.99)), Step::Waits, Wait::Settling, i == 0));
	CHECK(r.Paused());
	CHECK(Is(r.Check(false, Has(320, 0.99)), Step::Resumes) && !r.Paused()); // the 20th
}

PICTURE_TEST(PauseRuleCalmInARow) {
	PauseRule r;
	CHECK(r.Chosen(true, Has(100)));
	for (int i = 0; i < 19; i++) r.Check(false, Has(400));
	CHECK(Is(r.Check(false, Has(400, 1.0)), Step::Waits, Wait::Pressure, true)); // still thrashing: the count starts again
	for (int i = 0; i < 19; i++) CHECK(r.Check(false, Has(400)).step == Step::Waits);
	CHECK(r.Check(false, Has(-1)).step == Step::Same && r.Paused()); // unknown: neither counts nor clears
	CHECK(r.Check(false, Has(400)).step == Step::Resumes);
	CHECK(r.Chosen(true, Has(100)));
	for (int i = 0; i < 19; i++) r.Check(false, Has(400));
	r.NotChecked(); // off meanwhile
	CHECK(Is(r.Check(false, Has(400)), Step::Waits, Wait::Settling, true));
}

PICTURE_TEST(PauseRuleThrashing) {
	PauseRule r;
	for (int i = 0; i < 7; i++) CHECK(r.Check(false, Has(900, 40.1)).step == Step::Same);
	CHECK(r.Check(false, Has(900, 40.0)).step == Step::Same); // not above it: a new row
	for (int i = 0; i < 7; i++) CHECK(r.Check(false, Has(900, 90)).step == Step::Same);
	CHECK(r.Check(false, Has(900, 90)).step == Step::Pauses);
	for (int i = 0; i < 20; i++) r.Check(false, Has(900));
	CHECK(!r.Paused());
	CHECK(r.Check(false, Has(900, 90)).step == Step::Pauses); // again: at once
}

PICTURE_TEST(PauseRuleUpscalerStarts) {
	PauseRule r;
	CHECK(Is(r.Check(true, Has(5000)), Step::Waits, Wait::Upscaler, true) && r.Paused()); // whatever is free
	CHECK(Is(r.Check(true, Has(10, 90)), Step::Waits, Wait::Upscaler, false));
	CHECK(Is(r.Check(false, Has(200)), Step::Waits, Wait::Memory, true)); // it runs now, and has taken the room
	CHECK(Is(r.Check(false, Has(400)), Step::Waits, Wait::Settling, true));
	PauseRule unknown;
	CHECK(unknown.Check(true, Has(-1)).step == Step::Same && !unknown.Paused());
}

PICTURE_TEST(PauseRuleChoice) {
	PauseRule r;
	CHECK(r.Chosen(true, Has(319)) && r.Paused());
	CHECK(!r.Chosen(true, Has(320)) && !r.Paused());
	CHECK(r.Chosen(true, Has(0)) && !r.Chosen(true, Has(-1))); // nothing known refuses nothing
	CHECK(r.Chosen(true, Has(0)) && !r.Chosen(false, Has(0)) && !r.Paused()); // off is not paused
}

PICTURE_TEST(PauseRuleNames) {
	CHECK(std::strcmp(Name(Wait::Upscaler), "hlx_starting") == 0 && std::strcmp(Name(Wait::Memory), "memory") == 0);
	CHECK(std::strcmp(Name(Wait::Pressure), "memory_pressure") == 0 && std::strcmp(Name(Wait::Settling), "stabilizing") == 0);
}
