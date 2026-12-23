#include "graphics/picture/control/fallbackStore.h"
#include "picture/check.h"

#include <cstdlib>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

using namespace Picture::Control;

PICTURE_TEST(FallbackStoreKeepsTheNewestReportOfARow) {
	FallbackStore store;
	store.Report("upscaler", "A", "B", "x");
	store.Report("framegen", "C", "Off", "y");
	store.Report("upscaler", "A", "Off", "z", true);
	const auto all = store.All();
	CHECK(all.size() == 2 && all[0].row == "framegen" && all[1].row == "upscaler"); // (a new report goes to the end)
	CHECK(all[1].running == "Off" && all[1].why == "z" && all[1].waits && all[1].source == "kyty");
	CHECK(store.Revision() == 3);
}

PICTURE_TEST(FallbackStoreRepeatedReportIsNoNews) {
	FallbackStore store;
	store.Clear("upscaler");
	CHECK(store.Revision() == 0);
	store.Report("upscaler", "A", "B", "x");
	store.Report("upscaler", "A", "B", "x");
	CHECK(store.Revision() == 1);
	store.Report("upscaler", "A", "B", "other");
	CHECK(store.Revision() == 2);
	store.Clear("upscaler");
	CHECK(store.Revision() == 3 && store.All().empty());
}

PICTURE_TEST(FallbackStoreDropsTheOldestWhenFull) {
	FallbackStore store;
	for (size_t i = 0; i <= kMaxFallbacks; i++) store.Report("r" + std::to_string(i), "a", "b", "c");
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
			const bool ok  = all.size() == 1 && all[0].row == "framegen_inputs" && all[0].why == "a reason too long to be kept inside the string";
			ClearFallback("framegen_inputs");
			_exit(ok && RunningFallbacks().All().empty() ? 0 : 1);
		});
		ReportFallback("framegen_inputs", "FSR 3", "paused", "a reason too long to be kept inside the string", true);
		std::exit(2);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
