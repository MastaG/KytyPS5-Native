// When frame generation gives its memory back while it runs, and when it may take it again. One thread; one question every 250 ms: a title that
// loads an area can take hundreds of MiB within a second.
//
// Frame generation is what a picture can do without, so it is the one that goes when the system runs out: its buffers stand between a load
// spike and the end of a program (or, with the GPU window full, an evicted buffer under the native rings and a reset). That is an emergency
// only. While Linux makes room by moving other programs to swap it runs on; the short stalls this takes are expected. The use of the GPU
// window is not asked: while it runs, its own buffers are in that figure.
//
// It does not go to and fro: after a pause or a refusal there must be room for all it takes, with kMarginMiB more than a first start is asked
// for, for 5 seconds on end. A pause within a minute of the start doubles that time, up to 80 seconds; a minute without one makes it 5 again.
#pragma once
#include "graphics/picture/memory/room.h"

#include <cstdint>

namespace Picture::Memory {

class PauseRule {
public:
	static constexpr long   kPauseMiB    = kKeepMiB; // less headroom than this: at once
	static constexpr double kPauseStall  = 40.0;     // SystemMemory::stall above this is thrashing ...
	static constexpr int    kStallChecks = 8;        // ... when it lasts 2 s
	static constexpr long   kMarginMiB   = 128;
	static constexpr double kResumeStall = 1.0; // calm: below this
	static constexpr int    kCalmChecks = 20, kMostCalmChecks = 320; // 5 s, 80 s
	static constexpr int    kLongRun = 240; // checks: a minute

	enum class Wait : uint8_t { None, Memory, GpuWindow, Pressure, Settling };

	// It runs. True: it has to give its memory back now. An unknown headroom says nothing.
	bool MustPause(const SystemMemory& now);
	// It waits, after a pause, a refusal or another's start: what still for, None: it may take `need` MiB.
	Wait StillWaits(const SystemMemory& now, long need);
	// What it waits for is not memory: the calm counts from the end of that.
	void NotYet() { calm_ = 0; }

private:
	int calm_ = 0, stalled_ = 0, ran_ = 0; // checks in a row
	int needed_ = kCalmChecks;             // of calm_
};

} // namespace Picture::Memory
