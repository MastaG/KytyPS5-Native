// The dynamic cadence: pictures only for the vblanks the game misses. Which moment of the game a vblank shows, and so whether it is one of the
// real frames or a generated one, and where between its two.
//
// Real frames wait in a short queue. A vblank shows the game a little in the past, so that the frame after the shown moment is usually there: 60
// frames a second on 60 vblanks show as they come, 30 become 2x, 20 become 3x, 45 fill every third vblank.
//
// Two clocks (KYTY_FRAMEGEN_DYNAMIC_CLOCK), all times in vblanks:
//   tick    a frame's time is the whole vblank it arrived before, and a vblank shows the time (gap - 1) back, gap being the largest of the
//           last 8 arrival gaps. A game a little under half the refresh rate (PPSA38500: about 29 frames a second on 60) arrives 2, 2, ... 2, 3
//           apart: every 3 moves the shown time one back (a vblank repeats its content) and, 8 frames later, one forward (one is skipped):
//           two hitches per slow frame.
//   smooth  a frame's time is where between two vblanks it arrived, smoothed by the frames' own interval, and a vblank shows a time a fixed
//           latency back: the most any of the last 16 frames needed, raised at once and lowered by 0.02 a vblank. The content then moves one
//           vblank per vblank.
//
// Which of the pictures are real (KYTY_FRAMEGEN_DYNAMIC_REAL; on by default since 2026-12-28, PPSA38500: 39.9 against 35.8 real frames a second, n=2+2):
//   off     a vblank shows a real frame only where that is within 0.08 of the interval of the moment, else a generated one: even motion, and at 36
//           frames a second on 60 vblanks 48 generated pictures and 12 real ones.
//   on      every real frame is shown, on the vblank nearest to its time, up to half a vblank off it (one that has missed it and stands in the next one's way is left out); only the vblanks between two of them get generated
//           ones, at even steps from the one to the other: 24 at the same rate. Fewer pictures cost the game less; motion is less even.
#pragma once
#include "graphics/picture/framegen/arrivalClock.h"

#include <cstddef>
#include <cstdint>
#include <deque>

namespace Picture::FrameGen {

class DynamicCadence {
public:
	static constexpr size_t kQueue = 4;

	// What a vblank shows, of the two frames at the front of the queue once `passed` older ones are gone.
	struct Shows {
		size_t   passed   = 0;     // the oldest frames that can no longer be shown
		bool     between  = false; // the moment lies between the first frame and the second
		float    phase    = 0;     // ... this far: 0 the first, 1 the second
		bool     generate = false; // far enough from both for a generated picture
		bool     second   = false; // without one, the second frame is the nearer
		uint64_t apart    = 0;     // ... and how many vblanks there are between their arrivals
		double   real_time = 0, generated_time = 0; // the content time of either answer (for the pacing log)
	};

	// Every vblank, frames waiting or not: it is the clock.
	void Vblank(double now);
	// A real frame joins the queue. How many of the oldest are to be given up for it (0 or 1).
	size_t Arrived(double now);
	// Once a vblank, after Vblank, with a frame waiting: the latency moves with each call. `every_real`: as above.
	Shows Now(bool smooth, bool every_real = false);
	// The queue was emptied: the next frame starts over. The clock runs on.
	void Clear();
	[[nodiscard]] double Period() const { return period_; } // of a vblank, in seconds; 0: not known
	// The middle one of the last vblanks' lengths, 0 until there are enough: what a lasting decision is taken on. After a stall the vblanks that were missed are
	// told in a burst, and Period() is far too short for a while.
	[[nodiscard]] double SettledPeriod() const;
	static constexpr size_t kSettled = 240;

private:
	struct Real {
		uint64_t vblank = 0; // the first one after its arrival
		double   time   = 0; // the same as a fraction, smoothed
		bool     late   = false; // shown as soon as it is there (lateFrame.h)
		bool     on_screen = false; // it had its vblank (every_real)
	};

	double ArrivalTime(double now);
	double ShownTime(bool smooth);
	Shows  EveryReal(Shows s, double shown);

	std::deque<Real>     queue_; // the newest last
	std::deque<uint64_t> gaps_;  // between recent arrivals, in vblanks
	std::deque<double>   needed_; // the latency each recent frame would have needed
	std::deque<double>   lengths_; // of the last kSettled vblanks, in seconds
	uint64_t             vblanks_   = 0;
	double               vblank_at_ = 0, period_ = 0; // the last vblank and how long one is, in seconds (0: not known)
	ArrivalClock         clock_;
	double               latency_   = 1.0;
	int                  since_     = 0; // vblanks since a real frame was shown (every_real)
};

} // namespace Picture::FrameGen
