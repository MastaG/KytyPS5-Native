// The picture path's memory rule and the parsing under it (graphics/picture/memory): no GPU, no files.
#include "graphics/picture/memory/room.h"

#include <cstdio>
#include <cstdlib>

namespace {
using namespace Picture::Memory;

void Check(bool value, const char* message) {
	if (value) return;
	std::fprintf(stderr, "PictureMemoryTests: failed: %s\n", message);
	std::abort();
}

constexpr const char* kMeminfo  = "MemTotal:       15564000 kB\nMemFree:          150528 kB\nMemAvailable:     190464 kB\nAnonPages:       1048576 kB\n"
                                  "SwapTotal:      32000000 kB\nSwapFree:       31457280 kB\n";
constexpr const char* kStatus   = "Name:\tkyty_emulator\nVmRSS:\t  460800 kB\nRssAnon:\t  450560 kB\nRssFile:\t   10240 kB\n";
constexpr const char* kPressure = "some avg10=4.89 avg60=16.44 avg300=7.04 total=40082488\nfull avg10=4.76 avg60=15.94 avg300=6.81 total=38681339\n";

void TestParse() {
	const auto m = ParseSystemMemory(kMeminfo, kStatus, kPressure);
	Check(m.available == 186 && m.swappable == 1024 - 440 && m.Headroom() == 186 + 584, "the figures of a running game");
	Check(m.stall > 4.75 && m.stall < 4.77, "the \"full\" line, not \"some\"");
	Check(m.gpu == -1 && m.gpu_limit == -1, "the GPU's figures are read apart");
	const auto tight = ParseSystemMemory("MemAvailable: 90112 kB\nAnonPages: 460800 kB\nSwapFree: 102400 kB\n", kStatus, "");
	Check(tight.swappable == 10 && tight.stall == 0, "only what other programs hold can be swapped out");
	const auto none = ParseSystemMemory("", "", "");
	Check(none.available == -1 && none.Headroom() == -1 && none.swappable == 0, "nothing readable: unknown, not zero");
	Check(ParseSystemMemory("MemAvailable: 90112 kB\nAnonPages: 1048576 kB\nSwapFree: 0 kB\n", "", "").swappable == 0, "no swap, nothing to swap out");
}

void TestJudge() {
	SystemMemory m;
	Check(Judge(m, 700, 0) == Room::Fits, "nothing known refuses nothing");
	m.available = 187;
	m.gpu       = 13000;
	m.gpu_limit = 14336;
	// PPSA26344, FSR 3.1 from the start (2026-12-23): 187 MiB available, the game's own upscaler gives 224 back.
	Check(Judge(m, 240, 224) == Room::Fits, "1080p to 1440p fits once the game's memory is back");
	Check(Judge(m, 240, 0) == Room::NoMemory, "and not without");
	Check(Judge(m, 706, 224) == Room::NoMemory, "Scale 90 to 4K does not fit");
	Check(Judge(m, -1, 0) == Room::Fits, "a figure nobody measured refuses nothing");
	Check(Judge(m, 187 - kKeepMiB, 0) == Room::Fits && Judge(m, 187 - kKeepMiB + 1, 0) == Room::NoMemory, "the margin, to the MiB");
	m.available = 4000;
	Check(Judge(m, 14336 - kKeepGpuMiB - 13000, 0) == Room::Fits && Judge(m, 14336 - kKeepGpuMiB - 13000 + 1, 0) == Room::GpuFull,
	      "the GPU window ends the choice with memory to spare");
	Check(Judge(m, 100, 224) == Room::Fits, "less than before always fits here");
	m.available = 20;
	m.swappable = 300;
	Check(Judge(m, 200, 0) == Room::Fits, "what other programs can still give counts");
}
} // namespace

int main() {
	TestParse();
	TestJudge();
	std::printf("PictureMemoryTests: ok\n");
	return 0;
}
