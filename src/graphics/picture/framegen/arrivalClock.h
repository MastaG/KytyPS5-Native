// When the game's frames come, freed of their jitter: a part of the way from where a frame should have come to where it did. What both cadences
// show by at a fixed refresh rate, where a frame is taken at a vblank and so comes up to one late. In whatever unit the caller counts, vblanks here.
#pragma once
#include <algorithm>

namespace Picture::FrameGen {

class ArrivalClock {
public:
	// `pull`: so much of the way to where a frame did come; `learns`: so much of a new interval counts.
	constexpr explicit ArrivalClock(double pull = 0.25, double learns = 0.1): pull_(pull), learns_(learns) {}

	// A frame came at `raw`. Its smoothed time, always after the one before; `raw` itself for the first one (`follows` false) and after a pause.
	double Arrived(double raw, bool follows) {
		const double step = raw - last_raw_;
		last_raw_         = raw;
		if (!follows || step <= 0 || step > 6.0) {
			interval_ = 0;
			return time_ = raw;
		}
		interval_             = interval_ <= 0 ? step : interval_ + learns_ * (step - interval_);
		const double before   = time_;
		const double expected = before + interval_;
		return time_ = std::max(before + 0.25, expected + pull_ * (raw - expected));
	}
	[[nodiscard]] double Interval() const { return interval_; } // smoothed; 0: not known

private:
	double pull_, learns_;
	double interval_ = 0;
	double last_raw_ = 0; // not smoothed
	double time_     = 0; // the last frame's
};

} // namespace Picture::FrameGen
