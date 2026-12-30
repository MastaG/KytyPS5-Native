// When frame generation gives its memory back while it runs, and when it may take it again. One thread; one question every 250 ms.
//
// Frame generation is what a picture can do without, so it is the first that goes when the system runs out (memory/pressure.h). The use of the GPU
// window is not asked: while it runs, its own buffers are in that figure. It comes back as ReturnRule says.
#pragma once
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/returnRule.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

class PauseRule {
public:
	using Wait = ReturnRule::Wait;

	void Starts() { pressure_.Reset(); } // (how short the last run was in the end is nothing of this one's)
	// It runs. True: it has to give its memory back now.
	bool MustPause(const SystemMemory& now);
	// It waits, after a pause, a refusal or another's start: what still for, None: it may take `need` MiB.
	Wait StillWaits(const SystemMemory& now, long need);
	void NotYet() { back_.NotYet(); }

private:
	Pressure   pressure_;
	ReturnRule back_ {ReturnRule::kFrameGen};
};

} // namespace Picture::Memory
