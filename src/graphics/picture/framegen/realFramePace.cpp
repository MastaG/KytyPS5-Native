#include "graphics/picture/framegen/realFramePace.h"

#include <algorithm>
#include <utility>

namespace Picture::FrameGen {

double RealFramePace::Bounded(double wait) const {
	return std::clamp(wait, shortest_, 0.05);
}

void RealFramePace::Flip(double now, double grain) {
	const double gap = now - flip_;
	late_            = gap <= 0.25 ? late_frame_.Is(gap, interval_, 1.05 * grain) : interval_ > 0;
	if (!late_) interval_ = gap > 0.25 ? 0 : late_frame_.Learned(gap, interval_, 1.05 * grain, 0.2);
	if (interval_ == 0) latency_ = 0, known_ = 0;
	flip_ = now;
}

void RealFramePace::Generated(bool paced) {
	wait_ = paced ? Bounded(interval_ * 0.5) : 0;
	done_ = 0;
}

void RealFramePace::Done(double now, bool midway) {
	done_                = now;
	const double latency = now - flip_;
	if (midway && latency_ > 0 && interval_ > 0) wait_ = Bounded((interval_ + latency_ - latency) * 0.5);
	if (latency > 0 && latency < 0.1) {
		latency_ = latency_ == 0 ? latency : 0.9 * latency_ + 0.1 * latency;
		Note(latency);
	}
}

bool RealFramePace::Taken(double now, bool lead) {
	const bool on_time = IsDone() && now >= done_ + wait_ - (lead ? lead_ : 0.0) - 0.0005;
	due_               = done_ + wait_;
	wait_              = 0;
	return on_time;
}

void RealFramePace::Shown(double now) {
	if (now - due_ > 0.01) return;
	lead_ = std::clamp(lead_ + (std::exchange(first_, false) ? 1.0 : 0.1) * (now - due_), 0.0, 0.002);
}

bool RealFramePace::SetShortestFrame(double seconds) {
	const double wait    = std::clamp(seconds + kBeside, 0.004, 0.025);
	const bool   changed = wait != shortest_;
	shortest_            = wait;
	return changed;
}

} // namespace Picture::FrameGen
