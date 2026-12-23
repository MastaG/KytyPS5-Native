// When the game's frames come, freed of their jitter: a part of the way from where a frame should have come to where it did. What both cadences
// show by at a fixed refresh rate, where a frame is taken at a vblank and so comes up to one late. In whatever unit the caller counts, vblanks here.
#pragma once
#include "graphics/picture/framegen/lateFrame.h"

#include <algorithm>

namespace Picture::FrameGen {

class ArrivalClock {
public:
	// `pull`: so much of the way to where a frame did come; `learns`: so much of a new interval counts, after the first ones, whose mean it is if
	// `mean`; a new rate then counts from the frame that tells it.
	constexpr explicit ArrivalClock(double pull = 0.25, double learns = 0.1, bool mean = false): pull_(pull), learns_(learns), mean_(mean) {}

	// A frame came at `raw`. Its smoothed time, always after the one before; `raw` itself for the first one (`follows` false) or where the interval is not known.
	// A late one (lateFrame.h; `grain`: in vblanks) counts from where it came, and says nothing about the interval.
	double Arrived(double raw, bool follows, double grain = 1) {
		const double step = raw - last_raw_;
		last_raw_         = raw;
		late_             = false;
		if (!follows || step <= 0) {
			interval_ = 0;
			known_    = 0;
			return time_ = raw;
		}
		if (late_ = late_frame_.Is(step, interval_, grain); late_) return time_ = std::max(time_ + 0.25, raw);
		interval_             = late_frame_.Learned(step, interval_, grain, mean_ ? std::max(learns_, 1.0 / ++known_) : learns_);
		if (mean_ && late_frame_.Changed()) return time_ = std::max(time_ + 0.25, raw);
		const double before   = time_;
		const double expected = before + interval_;
		return time_ = std::max(before + 0.25, expected + pull_ * (raw - expected));
	}
	[[nodiscard]] double Interval() const { return interval_; } // smoothed; 0: not known
	[[nodiscard]] bool   Late() const { return late_; }         // the last one was
	[[nodiscard]] bool   Changed() const { return !late_ && late_frame_.Changed(); } // the last one told a new rate

private:
	double pull_, learns_;
	bool   mean_;
	double interval_ = 0;
	int    known_    = 0; // of how many frames
	double last_raw_ = 0; // not smoothed
	double time_     = 0; // the last frame's
	LateFrame late_frame_;
	bool      late_ = false;
};

} // namespace Picture::FrameGen
