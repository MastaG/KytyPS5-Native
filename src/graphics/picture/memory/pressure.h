// When the system is so short of memory that a stage gives its own back while it runs: its buffers then stand between the game's growth and a standstill,
// or the end of a program. One thread; one question every 250 ms: a title that loads an area can take hundreds of MiB within a second.
//
// Only what is available counts, not what the kernel could still swap out: PPSA10112 with an upscaler had 110 MiB of that all the time. It had 52 to 63
// available for 20 s, then the system stood still for 37 s, 30 s and longer (2026-12-23). A dip alone says nothing: PPSA26344 fell to between 33 and 62
// some ten times in two minutes, for two seconds at most, and ran on.
#pragma once
#include "graphics/picture/memory/room.h"

namespace Picture::Memory {

class Pressure {
public:
	static constexpr long   kLowMiB  = kKeepMiB; // less available than this ...
	static constexpr double kStall   = 40.0;     // ... or SystemMemory::stall above this, which is thrashing ...
	static constexpr int    kChecks  = 12;       // ... for 3 s on end
	static constexpr long   kGoneMiB = 32;       // less than this: at once

	// It is so now; the next answer needs a new row. Figures that are not known say nothing.
	bool TooMuch(const SystemMemory& now);
	void Reset() { short_ = 0; }

private:
	int short_ = 0; // checks in a row
};

} // namespace Picture::Memory
