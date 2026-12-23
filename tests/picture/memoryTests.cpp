#include "graphics/picture/memory/room.h"
#include "picture/check.h"

namespace {
using namespace Picture::Memory;

constexpr const char* kMeminfo  = "MemTotal:       15564000 kB\nMemFree:          150528 kB\nMemAvailable:     190464 kB\nAnonPages:       1048576 kB\n"
                                  "SwapTotal:      32000000 kB\nSwapFree:       31457280 kB\n";
constexpr const char* kStatus   = "Name:\tkyty_emulator\nVmRSS:\t  460800 kB\nRssAnon:\t  450560 kB\nRssFile:\t   10240 kB\n";
constexpr const char* kPressure = "some avg10=4.89 avg60=16.44 avg300=7.04 total=40082488\nfull avg10=4.76 avg60=15.94 avg300=6.81 total=38681339\n";

} // namespace

PICTURE_TEST(MemoryParse) {
	const auto m = ParseSystemMemory(kMeminfo, kStatus, kPressure);
	CHECK(m.available == 186 && m.swappable == 1024 - 440 && m.Headroom() == 186 + 584); // the figures of a running game
	CHECK(m.stall > 4.75 && m.stall < 4.77); // the "full" line, not "some"
	CHECK(m.gpu == -1 && m.gpu_limit == -1); // the GPU's figures are read apart
	const auto tight = ParseSystemMemory("MemAvailable: 90112 kB\nAnonPages: 460800 kB\nSwapFree: 102400 kB\n", kStatus, "");
	CHECK(tight.swappable == 10 && tight.stall == 0); // only what other programs hold can be swapped out
	const auto none = ParseSystemMemory("", "", "");
	CHECK(none.available == -1 && none.Headroom() == -1 && none.swappable == 0); // nothing readable: unknown, not zero
	CHECK(ParseSystemMemory("MemAvailable: 90112 kB\nAnonPages: 1048576 kB\nSwapFree: 0 kB\n", "", "").swappable == 0); // no swap, nothing to swap out
}

PICTURE_TEST(MemoryRoom) {
	SystemMemory m;
	CHECK(Judge(m, 700, 0) == Room::Fits); // nothing known refuses nothing
	m.available = 187;
	m.gpu       = 13000;
	m.gpu_limit = 14336;
	// PPSA26344, FSR 3.1 from the start (2026-12-23): 187 MiB available, the game's own upscaler gives 224 back.
	CHECK(Judge(m, 240, 224) == Room::Fits); // 1080p to 1440p fits once the game's memory is back
	CHECK(Judge(m, 240, 0) == Room::NoMemory); // and not without
	CHECK(Judge(m, 706, 224) == Room::NoMemory); // Scale 90 to 4K does not fit
	CHECK(Judge(m, -1, 0) == Room::Fits); // a figure nobody measured refuses nothing
	CHECK(Judge(m, 187 - kKeepMiB, 0) == Room::Fits && Judge(m, 187 - kKeepMiB + 1, 0) == Room::NoMemory); // the margin, to the MiB
	m.available = 4000;
	CHECK(Judge(m, 14336 - kKeepGpuMiB - 13000, 0) == Room::Fits && Judge(m, 14336 - kKeepGpuMiB - 13000 + 1, 0) == Room::GpuFull); // the GPU window ends the choice with memory to spare
	CHECK(Judge(m, 100, 224) == Room::Fits); // less than before always fits here
	m.available = 20;
	m.swappable = 300;
	CHECK(Judge(m, 200, 0) == Room::Fits); // what other programs can still give counts
}

// The one number for those who may not read the figures says the same as the figures.
PICTURE_TEST(MemoryMostThatFits) {
	for (const long available: {-1L, 0L, 43L, 700L, 6000L}) {
		for (const long swappable: {0L, 500L}) {
			for (const long gpu: {-1L, 5000L, 13500L, 15000L}) {
				for (const long limit: {-1L, 14336L}) {
					const SystemMemory now {available, swappable, 0.0, gpu, limit};
					const long         most = MostThatFits(now);
					for (const long need: {0L, 100L, 706L, 1143L, 9000L, most - 1, most, most < 1000000 ? most + 1 : most}) {
						if (need >= 0) CHECK((need <= most) == (Judge(now, need, 0) == Room::Fits));
					}
				}
			}
		}
	}
}
