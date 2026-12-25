// When a stage that was refused its memory, or has lost it in play, may take it: once there is room for all of it, with a margin on top, for some time on end.
// One thread; one question every 250 ms.
//
// The margin and the time keep it from going to and fro. The time is twice as long after each run that did not last, up to a limit. One that lasted leaves it as it
// is, and for each time as long again that it lasts it is halved: a title that loads an area has its picture back within seconds, one that is tight for good is left
// alone for longer and longer, and one that is now roomy, now tight is no way round that: a start more is paid for with the time that it ran.
#pragma once
#include <cstdint>
#include <limits>

#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

class ReturnRule {
public:
	static constexpr double kCalmStall = 1.0; // calm: SystemMemory::stall below this
	static constexpr double kChecksASec = 4;
	struct Pace {
		long margin_mib; // on top of what a first start is asked for (memory/room.h)
		int  calm;       // checks on end with room, before it may
		int  most_calm;  // the same when no run has lasted
		int  long_run;   // checks: a run of so many has lasted, and each further so many halve the time
	};
	// Frame generation: 5 s after a run that lasted, a minute or more; 10 s after the first that did not, up to 80 s.
	static constexpr Pace kFrameGen {.margin_mib = 128, .calm = 20, .most_calm = 320, .long_run = 240};
	// The upscaler: 5 s after a run that lasted, 5 minutes or more; 10 s after the first that did not, up to 10 min 40 s. A start of it takes seconds, in which its
	// server competes with the game for the memory, and the picture changes its look each time. So one that never lasts is started 10 times in the first hour and 5 to
	// 6 times in each one after that; one that is always lost just after 5 minutes, or that lasts in turns with any number of runs that do not, 12 times an hour at
	// most. The worst that any order of runs can bring is 16 in one hour (four at once, then runs that pay for them) and 12 in each one after it: returnRuleTests.cpp
	// tries them all. (That is for one size: a smaller picture that the player takes has not been tried, and gets a wait of its own.)
	// The margin: with what Judge keeps it leaves 128 MiB, and starts that had 127 or more left ran well (memory/room.h). Twice that would keep out PPSA26344, which
	// has 127 to 244 left.
	static constexpr Pace kUpscaler {.margin_mib = 64, .calm = 20, .most_calm = 2560, .long_run = 1200};

	explicit ReturnRule(const Pace& pace): pace_(pace), needed_(pace.calm) {}

	enum class Wait : uint8_t { None, Memory, GpuWindow, Pressure, Settling };

	void Runs(); // one more check of a run
	void Lost(long need = 0); // it has given its memory back, or was refused it. `need`: what it had asked for
	// It waits: what still for; None: it may take `need` MiB now. `given_back`: as Judge's.
	Wait StillWaits(const SystemMemory& now, long need, long given_back = 0);
	// What it waits for is not memory: the calm counts from the end of that.
	void              NotYet() { calm_ = 0; }
	[[nodiscard]] int    ChecksLeft() const { return needed_ - calm_; }     // while it is Settling
	[[nodiscard]] double CalmSec() const { return needed_ / kChecksASec; } // how long there has to be room on end

private:
	Pace pace_;
	int  calm_ = 0, ran_ = 0; // checks in a row
	int  needed_;             // of calm_
	long lost_at_ = std::numeric_limits<long>::max(); // the least that was asked for since a run has lasted
};

constexpr const char* Name(ReturnRule::Wait w) { // for log lines
	constexpr const char* kNames[] = {"", "memory", "gpu_limit", "memory_pressure", "stabilizing"};
	return kNames[static_cast<uint8_t>(w)];
}

} // namespace Picture::Memory
