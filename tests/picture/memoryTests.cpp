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
	CHECK(m.available == 186 && m.swappable == 1024 - 440); // the figures of a running game
	CHECK(m.stall > 4.75 && m.stall < 4.77); // the "full" line, not "some"
	CHECK(m.stalled_ms > 38681.3 && m.stalled_ms < 38681.4);
	CHECK(m.gpu == -1 && m.gpu_limit == -1); // the GPU's figures are read apart
	CHECK(m.swap_free == 30720);
	const auto tight = ParseSystemMemory("MemAvailable: 90112 kB\nAnonPages: 460800 kB\nSwapFree: 102400 kB\n", kStatus, "");
	CHECK(tight.swappable == 10 && tight.stall == 0 && tight.stalled_ms == -1); // only what other programs hold can be swapped out
	const auto none = ParseSystemMemory("", "", "");
	CHECK(none.available == -1 && none.swappable == 0 && none.swap_free == -1); // nothing readable: unknown, not zero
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
}

// Starts of 2026-12-23, as the log has them, and how they went. What other programs could still give is no room.
PICTURE_TEST(MemoryRoomOnTheBoard) {
	struct Start {
		const char* title;
		long        need, given_back, available, swappable;
		Room        room;
	};
	constexpr Start kStarts[] = {
	    {"PPSA10112, HLX FSR 4 at 4K: 34 left, stalls of up to 109 s, the helper killed", 677, 0, 659, 111, Room::NoMemory},
	    {"PPSA10112, FSR 3.1 at 4K: 44 left", 706, 0, 638, 153, Room::NoMemory},
	    {"PPSA21564, FSR 3.1 at 1440: 48 left, 3.9 s for the first frame", 334, 0, 339, 106, Room::NoMemory},
	    {"PPSA26344, FSR 3.1 at 1440, the least that was left at a good start: 102 in play", 240, 253, 114, 88, Room::Fits},
	    {"the same from the start: 79 in play", 240, 253, 131, 62, Room::Fits},
	    {"PPSA10112, FSR 3.1 from 1440: 160 in play", 444, 0, 684, 103, Room::Fits},
	    {"PPSA07631, HLX FSR 4 at 4K: 198 in play", 600, 0, 1216, 125, Room::Fits},
	    {"PPSA03671 with an upscaler, frame generation's start: 86 in play", 213, 0, 320, 106, Room::Fits},
	    {"PPSA26344, frame generation's start", 223, 0, 174, 66, Room::NoMemory},
	};
	for (const Start& s: kStarts) CHECK(Judge({.available = s.available, .swappable = s.swappable}, s.need, s.given_back) == s.room);
}

// PPSA26344 with FSR 3.1 from 1080 to 1440 (ip-s0-rmbk2-025733): 87 available beside it, and its end left 247 with the game's own memory still lent. It may start
// again there.
PICTURE_TEST(MemoryRestart) {
	const SystemMemory now {.available = 247, .swappable = 62};
	const Took         took = Measured(240, 247 - 87);
	CHECK(took.counted == 240 && took.measured == 160 && Judge(now, 240, 0) == Room::NoMemory);
	CHECK(CountedAgain(240, took) == 160 && Judge(now, CountedAgain(240, took), 0) == Room::Fits);
	CHECK(CountedAgain(200, took) == 160 && CountedAgain(120, took) == 120); // a smaller one takes no more than that
	CHECK(CountedAgain(334, took) == 254 && Judge(now, 254, 0) == Room::NoMemory); // a larger one takes the difference on top, and did not fit
	CHECK(CountedAgain(240, {}) == 240 && CountedAgain(-1, took) == -1);
	CHECK(CountedAgain(449, Measured(449, 460)) == 449); // never more than the bench's
	CHECK(Measured(240, 120).measured == 120 && Measured(240, 119).measured == 0 && Measured(-1, 100).measured == 0 && Measured(240, -30).measured == 0);
}

// The one number for those who may not read the figures says the same as the figures.
PICTURE_TEST(MemoryMostThatFits) {
	for (const long available: {-1L, 0L, 43L, 700L, 6000L}) {
		for (const long gpu: {-1L, 5000L, 13500L, 15000L}) {
			for (const long limit: {-1L, 14336L}) {
				const SystemMemory now {.available = available, .swappable = 500, .gpu = gpu, .gpu_limit = limit};
				const long         most = MostThatFits(now);
				for (const long need: {0L, 100L, 706L, 1143L, 9000L, most - 1, most, most < 1000000 ? most + 1 : most}) {
					if (need >= 0) CHECK((need <= most) == (Judge(now, need, 0) == Room::Fits));
				}
			}
		}
	}
}
