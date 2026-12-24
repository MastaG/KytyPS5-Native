#include "graphics/picture/memory/order.h"
#include "graphics/picture/memory/pauseRule.h"
#include "graphics/picture/memory/returnRule.h"
#include "picture/check.h"

#include <initializer_list>

using namespace Picture::Memory;
using Wait = PauseRule::Wait;
constexpr auto kPace = ReturnRule::kFrameGen;

namespace {
SystemMemory Has(long available, double stall = 0) {
	return {.available = available, .stall = stall};
}
int ChecksUntilItMay(PauseRule& r, long available, long need) {
	int n = 1;
	while (r.StillWaits(Has(available), need) != Wait::None) CHECK(++n < 10000);
	return n;
}
} // namespace

PICTURE_TEST(PauseRulePauses) { // as memory/pressure.h says; a new run begins with a new row
	PauseRule r;
	CHECK(!r.MustPause(Has(-1)) && r.MustPause(Has(31)));
	for (int i = 0; i < 11; i++) CHECK(!r.MustPause(Has(63)));
	CHECK(ChecksUntilItMay(r, 5000, 500) > 0);
	for (int i = 0; i < 11; i++) CHECK(!r.MustPause(Has(63)));
	CHECK(r.MustPause(Has(63)));
}

PICTURE_TEST(PauseRuleRoomForAllAndMore) {
	constexpr long kNeed = 500, kEnough = kNeed + 128 + 64;
	PauseRule      r;
	CHECK(r.StillWaits(Has(kEnough - 1), kNeed) == Wait::Memory);
	for (int i = 0; i < 19; i++) CHECK(r.StillWaits(Has(kEnough, 0.99), kNeed) == Wait::Settling);
	CHECK(r.StillWaits(Has(kEnough, 1.0), kNeed) == Wait::Pressure); // still busy: the count starts again
	CHECK(ChecksUntilItMay(r, kEnough, kNeed) == kPace.calm);
	for (int i = 0; i < 10; i++) CHECK(r.StillWaits(Has(kEnough), kNeed) == Wait::Settling);
	r.NotYet(); // something else came first
	CHECK(ChecksUntilItMay(r, kEnough, kNeed) == kPace.calm);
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
	runs(kPace.long_run); // it ran for a minute: no longer than the last time
	CHECK(ChecksUntilItMay(r, 5000, 500) == 320);
	runs(kPace.long_run * 3); // for three: half of half of it
	CHECK(ChecksUntilItMay(r, 5000, 500) == 80);
	runs(kPace.long_run * 10); // for long: as at first
	CHECK(ChecksUntilItMay(r, 5000, 500) == kPace.calm);
}

PICTURE_TEST(MemoryOrderUpscalerFirst) { // both want to start: one of them may, and it is the upscaler
	CHECK(MayTake(Stage::Upscaler, {.upscaler_ahead = true}) && !MayTake(Stage::FrameGen, {.upscaler_ahead = true}));
	CHECK(!MayTake(Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = true})); // it waits until that has given way
	CHECK(MayTake(Stage::FrameGen, {.framegen_holds = true}) && MayTake(Stage::FrameGen, {}));
	CHECK(!FrameGenGivesWay({.upscaler_ahead = true, .upscaler_soon = true}) && FrameGenGivesWay({.upscaler_ahead = true, .upscaler_takes = true})); // not for nothing
	CHECK(!MayTake(Stage::FrameGen, {.upscaler_soon = true}) && MayTake(Stage::Upscaler, {.upscaler_soon = true})); // one that has lost its memory is the first back
}
