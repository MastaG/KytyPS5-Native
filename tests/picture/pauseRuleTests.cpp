#include "graphics/picture/memory/pauseRule.h"
#include "picture/check.h"

#include <cstring>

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
} // namespace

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
