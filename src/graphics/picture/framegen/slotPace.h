// Fixed 2x at a fixed refresh rate: which refresh of the display shows the generated picture and which the real frame, RealFramePace's counterpart.
//
// Refreshes are counted in slots. The output's vblank, at which the game's flips are taken, comes every slot, or every second one and so on where the
// display is faster than the output (a 120 Hz screen and a title at 60 vblanks a second): the pictures use all of them, the title's clock stays.
// On a display whose rate is no multiple of the title's (60 on 90 or 144 Hz) the slots are the display's own refreshes, each from the moment at which a
// picture has to be handed over for it, and the title's vblanks, with their flips, come anywhere in between.
// A picture has an ideal time: the frame's smoothed arrival, the real frame half an interval after the generated one. It goes to the slot nearest to
// it, so that 30 frames a second stand 2/2 slots at 120 Hz, 40 stand 1/2, and what is left over at an odd rate is spread evenly. When both fall into
// one slot, or the next flip comes before the real frame's turn, the generated picture is the one that is not shown: the game never waits for it.
#pragma once
#include "graphics/picture/framegen/arrivalClock.h"
#include "graphics/picture/framegen/gpuLatency.h"

#include <array>
#include <cstdint>

namespace Picture::FrameGen {

class SlotPace {
public:
	static constexpr int64_t kNone = -1;
	struct Pair {
		int64_t generated = kNone; // its slot; none: it is not shown
		int64_t real      = kNone;
	};

	// The output's vblank, before its flip is taken: `slots` refreshes of the display until the next one. `lead`: how long before a vblank of the
	// display it comes, in seconds; 0: not known. `refresh`: of a display whose refreshes lie beside the title's vblanks, in seconds; `lead` is known then.
	void Tick(double now, double slots, double lead, double refresh = 0);
	// A real frame and the picture before it, at a vblank. `last`: the slot of the last picture there was, shown or waiting: these come after it.
	Pair Flip(double now, int64_t last);
	// The same for a frame that no picture is made before: it only tells when the game's frames come.
	void Passed(double now) { Arrive(CameAt(now)); }
	// The generated picture was done on the GPU so long after its flip. Where that is too late for the slot of the flip, it is shown a slot later, and
	// everything with it: a picture that is handed over unfinished stands a slot too short.
	void Done(double latency);
	[[nodiscard]] int Late() const { return late_; } // so many slots
	// The next pair follows no other: a pause, or frames shown by themselves.
	void Break() { follows_ = false; }

	[[nodiscard]] int64_t Slot(double now) const;             // the one that is on now
	[[nodiscard]] double  In(int64_t slot, double now) const; // seconds until it begins, 0 or less: it has begun
	[[nodiscard]] double  Period() const { return period_; }  // of a slot; 0: not known
	[[nodiscard]] double  Slots() const { return slots_; }     // of a vblank

private:
	[[nodiscard]] double Position(double now) const;
	[[nodiscard]] double CameAt(double now) const { return beside_ ? Position(now) : static_cast<double>(Slot(now)); } // a flip, in slots
	double               Arrive(double at); // its ideal time without the GPU's part

	double  base_    = 0; // the last vblank, in slots: whole ones but for `beside_`
	double  slots_   = 1;
	bool    beside_  = false; // the slots are not counted from the title's vblanks
	double  tick_at_ = 0, period_ = 0, lead_ = 0; // seconds

	ArrivalClock                clock_ {0.15, 0.05, true}; // (steadier than the dynamic cadence's: a pattern of refreshes shows every jump)
	bool                        follows_ = false;
	std::array<double, 16>      needed_ {}; // how much later than its smoothed time each of the last frames came
	size_t                      frames_ = 0;
	double                      lag_    = 0; // the pictures' ideal times are so much later, 0 to 1: the most that was needed, given back slowly
	GpuLatency                  latency_;
	int                         late_ = 0; // slots, for the GPU
	int64_t                     generated_held_ = 0, real_held_ = 0; // slots, in the last pair; 0: there was none
};

// Whether a second picture for each of the game's frames is worth making: not when the display has no refresh for it.
class RoomForTwo {
public:
	// Once a flip. `interval` between the game's frames and the display's `shortest` one, in seconds (0: not known, there is room). With VRR (`follows`)
	// two have to fit: a real frame stands for as long as it takes then, which nothing makes more even. At a fixed rate one generated picture in five
	// frames still fills a refresh that would repeat.
	bool Flip(double interval, double shortest, bool follows) {
		const double refreshes = interval > 0 && shortest > 0 ? interval / shortest : 9;
		const double none = follows ? 1.9 : 1.1, again = follows ? 1.95 : 1.2;
		const bool   against = room_ ? refreshes < none : refreshes > again;
		in_a_row_            = against ? in_a_row_ + 1 : 0;
		if (in_a_row_ >= kFlips) {
			room_     = !room_;
			in_a_row_ = 0;
		}
		return room_;
	}
	[[nodiscard]] bool Room() const { return room_; }

private:
	static constexpr int kFlips = 30; // so many in a row decide it
	bool                 room_  = true;
	int                  in_a_row_ = 0;
};

} // namespace Picture::FrameGen
