// When frame generation gives its memory back for a while, and when it takes it again.
#pragma once
#include "graphics/picture/memory/room.h"

#include <atomic>
#include <cstdint>

namespace Picture::Memory {

// Frame generation is what a picture can do without, so it is the one that goes when the system runs out: its buffers stand between a load
// spike and the end of a program (or, with the GPU window full, an evicted buffer under the native rings and a reset). That is an emergency
// only. While Linux makes room by moving other programs to swap it runs on; the short stalls this takes are expected. The use of the GPU
// window is not asked: while it runs, its own buffers are in that figure.
//
// It also steps aside while an upscaler starts: the memory it holds then goes to the upscaler, and it comes back when that one runs.
//
// One check every 250 ms: a title that loads an area can take hundreds of MiB within a second.
class PauseRule {
public:
	static constexpr long   kPauseMiB    = kKeepMiB; // less headroom than this: pause at once
	static constexpr long   kResumeMiB   = 320;      // the pause level, the about 200 MiB a pause has freed, and a margin
	static constexpr int    kCalmChecks  = 20;       // 5 s of room and calm before it resumes
	static constexpr double kPauseStall  = 40.0;     // SystemMemory::stall above this is thrashing ...
	static constexpr int    kStallChecks = 8;        // ... when it lasts 2 s
	static constexpr double kResumeStall = 1.0;      // calm: below this

	enum class Step : uint8_t { Same, Pauses, Resumes, Waits };
	enum class Wait : uint8_t { None, Upscaler, Memory, Pressure, Settling };
	struct Answer {
		Step step       = Step::Same; // Same: it goes on running, or nothing is known. Waits: paused, and it stays so.
		Wait wait       = Wait::None; // for Waits: what for
		bool new_reason = false;      // for Waits: another one than at the last check that waited
	};

	constexpr PauseRule() = default;

	// The player's choice (any thread). Switched on without the room to resume it starts paused, instead of taking the memory first and
	// giving it back at the next check. An unknown figure lets it start. Returns Paused().
	bool Chosen(bool on, const SystemMemory& now);

	// One check, always from the same thread. An unknown headroom changes nothing.
	Answer Check(bool upscaler_starting, const SystemMemory& now);
	void   NotChecked(); // instead of a check, while frame generation is off or the rule is switched off: waiting starts anew

	bool Paused() const { return paused_.load(std::memory_order_relaxed); } // any thread

private:
	Wait WaitsFor(bool upscaler_starting, const SystemMemory& now);

	std::atomic<bool> paused_ {false};
	// The checking thread's own. A pause does not clear `stalled_`: after one for thrashing, the next stalled check pauses again at once.
	int  calm_ = 0, stalled_ = 0; // checks in a row
	Wait last_wait_ = Wait::None;
};

constexpr const char* Name(PauseRule::Wait w) { // for log lines
	switch (w) {
		case PauseRule::Wait::None: break;
		case PauseRule::Wait::Upscaler: return "hlx_starting";
		case PauseRule::Wait::Memory: return "memory";
		case PauseRule::Wait::Pressure: return "memory_pressure";
		case PauseRule::Wait::Settling: return "stabilizing";
	}
	return "";
}

} // namespace Picture::Memory
