#include "graphics/picture/framegen/dynamicCadence.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Picture::FrameGen {

void DynamicCadence::Vblank(double now) {
	vblanks_++;
	if (vblank_at_ > 0) {
		const double since = now - vblank_at_;
		if (since > 0.002 && since < 0.1) period_ = period_ <= 0 ? since : period_ + 0.05 * (since - period_);
		lengths_.push_back(since);
		if (lengths_.size() > kSettled) lengths_.pop_front();
	}
	vblank_at_ = now;
}

double DynamicCadence::SettledPeriod() const {
	if (lengths_.size() < kSettled) return 0;
	std::vector<double> sorted(lengths_.begin(), lengths_.end());
	const auto          middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
	std::nth_element(sorted.begin(), middle, sorted.end());
	return *middle;
}

double DynamicCadence::ArrivalTime(double now) {
	const bool   clock_runs = period_ > 0 && vblank_at_ > 0;
	const double raw        = clock_runs ? static_cast<double>(vblanks_) + std::clamp((now - vblank_at_) / period_, 0.0, 1.0)
	                                     : static_cast<double>(vblanks_ + 1);
	const double before     = queue_.empty() ? 0 : queue_.back().time;
	const double time       = clock_.Arrived(raw, !queue_.empty());
	if (clock_.Interval() == 0 || clock_.Late()) return time; // the first one, or one that says nothing of the latency
	if (clock_.Changed()) needed_.clear(); // (what the frames of another rate needed is not theirs)
	needed_.push_back(static_cast<double>(vblanks_ + 1) - before - 1.0);
	if (needed_.size() > 16) needed_.pop_front();
	return time;
}

size_t DynamicCadence::Arrived(double now) {
	Real real {vblanks_ + 1, ArrivalTime(now)};
	real.late = clock_.Late();
	if (!queue_.empty()) {
		gaps_.push_back(real.vblank - queue_.back().vblank);
		if (gaps_.size() > 8) gaps_.pop_front();
	}
	queue_.push_back(real);
	if (queue_.size() <= kQueue) return 0;
	queue_.pop_front(); // (a stall)
	return 1;
}

double DynamicCadence::ShownTime(bool smooth) {
	if (!smooth) {
		uint64_t gap = 1;
		for (const uint64_t g: gaps_) gap = std::max(gap, g);
		return static_cast<double>(vblanks_ - (std::min<uint64_t>(gap, 4) - 1));
	}
	double needed = 1.0;
	for (const double n: needed_) needed = std::max(needed, n);
	// Never more than the game's interval, which has to be waited for a frame to make pictures towards, or half of it and a vblank.
	needed = std::min({needed, 4.0, std::max({1.0, clock_.Interval() + 0.1, 0.5 * clock_.Interval() + 1})});
	latency_ += std::clamp(needed - latency_, std::clamp(0.1 * (needed - latency_), -0.15, -0.02), 0.5); // (much too long, after a slow stretch: quickly)
	return static_cast<double>(vblanks_) - latency_;
}

// The first of the queue, unless it has been: then the second, if this is the vblank nearest to its time, or a picture between the two.
DynamicCadence::Shows DynamicCadence::EveryReal(Shows s, double shown) {
	since_++;
	Real&      a       = queue_[0];
	const auto until   = [shown](const Real& r) { return static_cast<int>(std::lround(std::clamp(r.time - shown, -60.0, 60.0))); }; // vblanks to its own
	const bool missed  = shown - a.time > 0.6 && queue_.size() >= 2 && until(queue_[1]) <= 0; // ... and the next one's is this: or all stay one late from here on
	if (!a.on_screen && !missed) {
		a.on_screen = true;
		since_      = 0;
		return s;
	}
	if (queue_.size() < 2) return s; // (it stays)
	Real& b     = queue_[1];
	s.between   = true;
	s.apart     = b.vblank - a.vblank;
	s.real_time = b.time;
	s.second    = true;
	if (until(b) <= 0) {
		b.on_screen = true;
		since_      = 0;
		return s;
	}
	s.phase          = static_cast<float>(since_) / static_cast<float>(since_ + until(b));
	s.generate       = true;
	s.second         = s.phase >= 0.5f;
	s.real_time      = s.second ? b.time : a.time;
	s.generated_time = a.time + static_cast<double>(s.phase) * (b.time - a.time);
	return s;
}

DynamicCadence::Shows DynamicCadence::Now(bool smooth, bool every_real) {
	const double shown = ShownTime(smooth);
	const auto   when  = [smooth](const Real& r) { return smooth ? r.time : static_cast<double>(r.vblank); };
	Shows        s;
	for (size_t i = 0; i < queue_.size(); i++) { // the newest frame at or before the moment
		if (when(queue_[i]) <= shown || queue_[i].late) s.passed = i;
	}
	queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(s.passed));
	const Real& a = queue_[0];
	s.real_time   = a.time;
	if (every_real) return EveryReal(s, shown);
	if (queue_.size() < 2) return s;
	const Real&  b    = queue_[1];
	const double from = when(a), to = when(b);
	s.between         = shown > from; // (and b is after the moment, or it were the first)
	if (!s.between) return s;
	s.phase          = static_cast<float>((shown - from) / (to - from));
	s.generate       = s.phase > 0.08f && s.phase < 0.92f;
	s.second         = s.phase >= 0.5f;
	s.apart          = b.vblank - a.vblank;
	s.real_time      = s.second ? b.time : a.time;
	s.generated_time = a.time + static_cast<double>(s.phase) * (b.time - a.time); // (in arrival time, whichever clock chose it)
	return s;
}

void DynamicCadence::Clear() {
	queue_.clear();
	gaps_.clear();
	needed_.clear();
	since_ = 0;
}

} // namespace Picture::FrameGen
