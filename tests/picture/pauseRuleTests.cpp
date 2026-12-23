#include "graphics/picture/memory/order.h"
#include "graphics/picture/memory/pauseRule.h"
#include "picture/check.h"

#include <initializer_list>

using namespace Picture::Memory;
using Wait = PauseRule::Wait;

namespace {
SystemMemory Has(long headroom, double stall = 0) {
	SystemMemory m;
	m.available = headroom < 0 ? -1 : headroom / 2; // (half free, half other programs': only the sum counts)
	m.swappable = headroom < 0 ? 500 : headroom - headroom / 2;
	m.stall     = stall;
	return m;
}
int ChecksUntilItMay(PauseRule& r, long headroom, long need) {
	int n = 1;
	while (r.StillWaits(Has(headroom), need) != Wait::None) CHECK(++n < 10000);
	return n;
}
} // namespace

PICTURE_TEST(PauseRuleMemoryShort) {
	PauseRule r;
	CHECK(!r.MustPause(Has(64)) && r.MustPause(Has(63))); // the last MiB that is enough
	CHECK(!r.MustPause(Has(-1))); // unknown says nothing
}

PICTURE_TEST(PauseRuleThrashing) {
	PauseRule r;
	for (int i = 0; i < 7; i++) CHECK(!r.MustPause(Has(900, 40.1)));
	CHECK(!r.MustPause(Has(900, 40.0))); // not above it: a new row
	for (int i = 0; i < 7; i++) CHECK(!r.MustPause(Has(900, 90)));
	CHECK(r.MustPause(Has(900, 90)));
	for (int i = 0; i < 7; i++) CHECK(!r.MustPause(Has(900, 90))); // after a pause the count starts again
	CHECK(r.MustPause(Has(900, 90)));
}

PICTURE_TEST(PauseRuleRoomForAllAndMore) {
	constexpr long kNeed = 500, kEnough = kNeed + 128 + 64;
	PauseRule      r;
	CHECK(r.StillWaits(Has(kEnough - 1), kNeed) == Wait::Memory);
	for (int i = 0; i < 19; i++) CHECK(r.StillWaits(Has(kEnough, 0.99), kNeed) == Wait::Settling);
	CHECK(r.StillWaits(Has(kEnough, 1.0), kNeed) == Wait::Pressure); // still busy: the count starts again
	CHECK(ChecksUntilItMay(r, kEnough, kNeed) == PauseRule::kCalmChecks);
	for (int i = 0; i < 10; i++) CHECK(r.StillWaits(Has(kEnough), kNeed) == Wait::Settling);
	r.NotYet(); // something else came first
	CHECK(ChecksUntilItMay(r, kEnough, kNeed) == PauseRule::kCalmChecks);
	SystemMemory full = Has(5000);
	full.gpu          = 14336 - 256 - 128 - kNeed + 1;
	full.gpu_limit    = 14336;
	CHECK(r.StillWaits(full, kNeed) == Wait::GpuWindow);
	full.gpu--;
	CHECK(r.StillWaits(full, kNeed) == Wait::Settling);
}

PICTURE_TEST(PauseRuleWaitsLongerEachTime) {
	PauseRule r;
	const auto runs = [&r](int checks) {
		for (int i = 0; i < checks; i++) CHECK(!r.MustPause(Has(900)));
		CHECK(r.MustPause(Has(10)));
	};
	for (const int calm: {40, 80, 160, 320, 320}) { // a pause soon after the start, again and again: 10 s to 80 s
		runs(3);
		CHECK(ChecksUntilItMay(r, 5000, 500) == calm);
	}
	runs(PauseRule::kLongRun); // it ran for more than a minute: as at first
	CHECK(ChecksUntilItMay(r, 5000, 500) == PauseRule::kCalmChecks);
}

PICTURE_TEST(MemoryOrderUpscalerFirst) { // both want to start: one of them may, and it is the upscaler
	CHECK(MayTake(Stage::Upscaler, {.upscaler_ahead = true}) && !MayTake(Stage::FrameGen, {.upscaler_ahead = true}));
	CHECK(!MayTake(Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = true})); // it waits until that has given way
	CHECK(MayTake(Stage::FrameGen, {.framegen_holds = true}) && MayTake(Stage::FrameGen, {}));
}
