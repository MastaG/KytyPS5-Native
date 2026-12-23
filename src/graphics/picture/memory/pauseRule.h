// When frame generation gives its memory back while it runs, and when it may take it again. One thread; one question every 250 ms.
//
// Frame generation is what a picture can do without, so it is the first that goes when the system runs out (memory/pressure.h). The use of the GPU
// window is not asked: while it runs, its own buffers are in that figure.
//
// It does not go to and fro: after a pause or a refusal there must be room for all it takes, with kMarginMiB more than a first start is asked
// for, for 5 seconds on end. A pause within a minute of the start doubles that time, up to 80 seconds; a minute without one makes it 5 again.
#pragma once
#include <cstdint>

#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

class PauseRule {
public:
	static constexpr long   kMarginMiB   = 128;
	static constexpr double kResumeStall = 1.0; // calm: below this
	static constexpr int    kCalmChecks = 20, kMostCalmChecks = 320; // 5 s, 80 s
	static constexpr int    kLongRun = 240; // checks: a minute

	enum class Wait : uint8_t { None, Memory, GpuWindow, Pressure, Settling };

	// It runs. True: it has to give its memory back now.
	bool MustPause(const SystemMemory& now);
	// It waits, after a pause, a refusal or another's start: what still for, None: it may take `need` MiB.
	Wait StillWaits(const SystemMemory& now, long need);
	// What it waits for is not memory: the calm counts from the end of that.
	void NotYet() { calm_ = 0; }

private:
	Pressure pressure_;
	int      calm_ = 0, ran_ = 0;    // checks in a row
	int      needed_ = kCalmChecks; // of calm_
};

} // namespace Picture::Memory
