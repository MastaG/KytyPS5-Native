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

	explicit Pressure(int gone_checks = 1): gone_checks_(gone_checks) {} // of kGoneMiB, on end

	// It is so now; the next answer needs a new row. Figures that are not known say nothing.
	bool TooMuch(const SystemMemory& now);
	void Reset() { short_ = gone_ = 0; }
	static bool Short(const SystemMemory& now) { return BelowMargin(now.available) || (now.available >= 0 && now.stall > kStall); }
	// Less is there than what a start leaves (memory/room.h): what fails now fails for that.
	static constexpr bool BelowMargin(long available) { return available >= 0 && available < kLowMiB; }

private:
	int gone_checks_;
	int short_ = 0, gone_ = 0; // checks in a row
};

// The same for the upscaler, which goes second (memory/order.h): not while frame generation has memory, for that is asked the same question and goes. What is
// left then is looked at anew. Should it stay for kForTheFirst all the same, with the system as short as before, the upscaler goes.
//
// Its way back is a start of seconds, and the picture changes twice (memory/returnRule.h), so it asks for more than one look at next to nothing, and a stall alone
// does not end it: that is an average of 10 s, which stays high after a standstill when the memory is there again, and none above 3 was ever logged to set a mark by.
//
// A frame that its server is late with ends it sooner, after 0.5 s (upscale/helperLink.h, kFrameMs). Whichever comes first, it is one end, for lack of memory
// (upscale/session.h, NoteShort).
class SecondPressure {
public:
	static constexpr int kForTheFirst = 20; // checks: 5 s
	static constexpr int kGoneChecks  = 2;

	bool TooMuch(SystemMemory now, bool first_holds);

private:
	Pressure pressure_ {kGoneChecks};
	bool     first_held_ = false;
	int      waits_      = 0; // checks since the first one had to go
};

} // namespace Picture::Memory
