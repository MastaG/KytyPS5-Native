#include "graphics/picture/framegen/dynamicCadence.h"

#include <algorithm>

namespace Picture::FrameGen {

void DynamicCadence::Vblank(double now) {
	vblanks_++;
	if (vblank_at_ > 0) {
		const double since = now - vblank_at_;
		if (since > 0.002 && since < 0.1) period_ = period_ <= 0 ? since : period_ + 0.05 * (since - period_);
	}
	vblank_at_ = now;
}

// Smoothed: a quarter of the way from where the frame should have come to where it did, and always after the one before.
double DynamicCadence::ArrivalTime(double now) {
	const bool   clock_runs = period_ > 0 && vblank_at_ > 0;
	const double raw        = clock_runs ? static_cast<double>(vblanks_) + std::clamp((now - vblank_at_) / period_, 0.0, 1.0)
	                                     : static_cast<double>(vblanks_ + 1);
	const double step       = raw - last_raw_;
	last_raw_               = raw;
	if (queue_.empty() || step <= 0 || step > 6.0) { // the first one, or after a pause: no interval yet
		interval_ = 0;
		return raw;
	}
	interval_             = interval_ <= 0 ? step : interval_ + 0.1 * (step - interval_);
	const double before   = queue_.back().time;
	const double expected = before + interval_;
	needed_.push_back(static_cast<double>(vblanks_ + 1) - before - 1.0);
	if (needed_.size() > 16) needed_.pop_front();
	return std::max(before + 0.25, expected + 0.25 * (raw - expected));
}

size_t DynamicCadence::Arrived(double now) {
	const Real real {vblanks_ + 1, ArrivalTime(now)};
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
	latency_ += std::clamp(std::min(needed, 4.0) - latency_, -0.02, 0.5);
	return static_cast<double>(vblanks_) - latency_;
}

DynamicCadence::Shows DynamicCadence::Now(bool smooth) {
	const double shown = ShownTime(smooth);
	const auto   when  = [smooth](const Real& r) { return smooth ? r.time : static_cast<double>(r.vblank); };
	Shows        s;
	for (size_t i = 0; i < queue_.size(); i++) { // the newest frame at or before the moment
		if (when(queue_[i]) <= shown) s.passed = i;
	}
	queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(s.passed));
	const Real& a = queue_[0];
	s.real_time   = a.time;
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
}

} // namespace Picture::FrameGen
