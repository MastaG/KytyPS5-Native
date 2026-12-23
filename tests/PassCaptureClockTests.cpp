// When the pass capture has a window open (native_gpu/passCaptureClock.h): by the game's flips and the time alone, also when the translator
// has not seen a pass, as with a title whose buffers run as it wrote them.

#include "graphics/native_gpu/passCaptureClock.h"

#include <cstdio>
#include <vector>

namespace {
int g_failures = 0;
#define CHECK(x)                                                                                                                                              \
	do {                                                                                                                                                      \
		if (!(x)) {                                                                                                                                           \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                                                                          \
			g_failures++;                                                                                                                                     \
		}                                                                                                                                                     \
	} while (false)

using NativePassCapture::CaptureClock;
using Event = CaptureClock::Event;
constexpr CaptureClock::Rules kRules {.start = 45, .every = 20, .windows = 3, .frames = 6, .max_secs = 4, .max_records = 100};

// 60 flips a second for two minutes, and not one pass.
void TestWithoutAPass() {
	CaptureClock        clock(kRules);
	std::vector<double> opened;
	int                 closed = 0;
	for (int n = 0; n < 120 * 60; n++) {
		const double now   = 1000 + n / 60.0;
		const auto   event = clock.Flip(3, now);
		if (event == Event::Opened) opened.push_back(clock.Seconds(now));
		if (event == Event::Closed) {
			closed++;
			CHECK(clock.Frame() == 6 && clock.Records() == 0 && clock.Window() == closed - 1);
		}
		CHECK(clock.Open() == (static_cast<int>(opened.size()) > closed));
	}
	CHECK(opened.size() == 3 && closed == 3);
	for (size_t i = 0; i < opened.size(); i++) CHECK(opened[i] >= 45 + 20.0 * static_cast<double>(i) && opened[i] < 45.1 + 20.0 * static_cast<double>(i));
}
CaptureClock Opened(double* now) {
	CaptureClock clock(kRules);
	CHECK(clock.Flip(1, 10) == Event::None && clock.Flip(1, 54.9) == Event::None && !clock.Open());
	CHECK(clock.Flip(1, 55) == Event::Opened && clock.Open() && clock.Frame() == 0);
	*now = 55;
	return clock;
}
// The game shows a loading screen, or stops: the window ends by the time, and by the number of passes.
void TestEndsWithoutFlips() {
	double now   = 0;
	auto   clock = Opened(&now);
	CHECK(clock.Passed(now + 3.9) == Event::None && clock.Open());
	CHECK(clock.Passed(now + 4) == Event::Closed && !clock.Open() && clock.Passed(now + 5) == Event::None);
	auto many = Opened(&now);
	for (int i = 0; i < 99; i++) many.Record();
	CHECK(many.Passed(now) == Event::None);
	many.Record();
	CHECK(many.Passed(now) == Event::Closed && many.Records() == 100);
}
// One flip that two paths report is one; a path that only the start used counts nothing on.
void TestPaths() {
	CaptureClock clock(kRules);
	for (int i = 0; i < 20; i++) clock.Flip(2, 0);
	for (int i = 0; i < 20; i++) clock.Flip(3, 1), clock.Flip(6, 1);
	CHECK(clock.Flip(3, 45) == Event::Opened);
	for (int i = 0; i < 5; i++) CHECK(clock.Flip(6, 45.1) == Event::None && clock.Flip(3, 45.1) == Event::None);
	CHECK(clock.Frame() == 5);
	CHECK(clock.Flip(6, 45.2) == Event::None && clock.Flip(3, 45.2) == Event::Closed && clock.Frame() == 6);
}
} // namespace

int main() {
	TestWithoutAPass();
	TestEndsWithoutFlips();
	TestPaths();
	std::printf(g_failures == 0 ? "pass_capture_clock_tests: ok\n" : "pass_capture_clock_tests: %d failed\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
