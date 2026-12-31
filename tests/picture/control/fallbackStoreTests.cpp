#include "graphics/picture/control/fallbackStore.h"
#include "picture/check.h"
#include "picture/control/madeFallbacks.h"

#include <cstdlib>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

using namespace Picture::Control;
using namespace PictureTests;

PICTURE_TEST(FallbackStoreKeepsTheNewestReportOfARow) {
	FallbackStore store;
	store.Report(Off("upscaler", "A", kGame, {Because::Stopped}));
	store.Report(Off("framegen", "C", kNothing, {Because::NoStart}));
	store.Report(Paused("upscaler", "A", kPlainly, {Because::Memory}));
	const auto all = store.All();
	CHECK(all.size() == 2 && all[0].row == "framegen" && all[1].row == "upscaler"); // (a new report goes to the end)
	CHECK(all[1].value == "plain" && all[1].code == Because::Memory && all[1].state == FallbackState::Paused && all[1].source == "kyty");
	CHECK(store.Revision() == 3);
}

PICTURE_TEST(FallbackStoreRepeatedReportIsNoNews) {
	FallbackStore store;
	store.Clear("upscaler");
	CHECK(store.Revision() == 0);
	store.Report(Off("upscaler", "A", kGame, {Because::Stopped}));
	store.Report(Off("upscaler", "A", kGame, {Because::Stopped}));
	CHECK(store.Revision() == 1);
	store.Report(Off("upscaler", "A", kGame, {Because::NoStart}));
	CHECK(store.Revision() == 2);
	store.Clear("upscaler");
	CHECK(store.Revision() == 3 && store.All().empty());
}

PICTURE_TEST(FallbackStoreDropsTheOldestWhenFull) {
	FallbackStore store;
	for (size_t i = 0; i <= kMaxFallbacks; i++) store.Report(Off("r" + std::to_string(i), "a", kGame, {Because::Stopped}));
	const auto all = store.All();
	CHECK(all.size() == kMaxFallbacks && all.front().row == "r1" && all.back().row == "r" + std::to_string(kMaxFallbacks));
}

// As emulator.cpp does it: the handler is registered before the first report, so it runs after a static of that later moment is destroyed.
PICTURE_TEST(RunningFallbacksOutlastTheExitHandlers) {
	const pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		std::atexit([] {
			const auto all = RunningFallbacks().All();
			const bool ok  = all.size() == 1 && all[0].row == "framegen_inputs" && all[0].why == WhyText({Because::HudUnknown}) // (too long to be kept inside the string)
			                 ;
			ClearFallback("framegen_inputs");
			_exit(ok && RunningFallbacks().All().empty() ? 0 : 1);
		});
		ReportFallback("framegen_inputs", {.asked = "FSR 3", .why = {Because::HudUnknown}, .state = FallbackState::Paused});
		std::exit(2);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
