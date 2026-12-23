#include "graphics/picture/framegen/slotPace.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Picture::FrameGen {

namespace {
// A picture has to be there so long before the display's vblank to be on it: gamescope puts its frame together 2 to 3 ms ahead.
constexpr double kTaken = 0.0025;
// Ideal times lie so far behind the slot's middle: those of even rates are then nowhere near the edge between two slots, where a little noise would
// put a picture now into the one and now into the other.
constexpr double kInside = 0.125;
// ... and so far, in slots, a picture may be from its time to carry the row on in which the last ones were shown.
constexpr double kCarriesOn = 0.65;
} // namespace

void SlotPace::Tick(double now, int slots, double lead) {
	if (tick_at_ > 0) {
		const double since = (now - tick_at_) / slots_;
		if (since > 0.002 && since < 0.1) period_ = period_ <= 0 ? since : period_ + 0.05 * (since - period_);
	}
	base_ += slots_;
	if (slots != slots_) { // another display: another unit
		period_  = 0;
		follows_ = false;
	}
	slots_   = slots;
	tick_at_ = now;
	lead_    = lead;
}

double SlotPace::Position(double now) const {
	const double since = period_ > 0 ? (now - tick_at_) / period_ : 0;
	return static_cast<double>(base_) + std::clamp(since, 0.0, static_cast<double>(slots_));
}

int64_t SlotPace::Slot(double now) const {
	return static_cast<int64_t>(std::floor(Position(now) + 0.05)); // (a wait may end a little early)
}

double SlotPace::In(int64_t slot, double now) const {
	if (slot <= Slot(now)) return 0;
	return period_ > 0 ? (static_cast<double>(slot) - Position(now)) * period_ : std::numeric_limits<double>::infinity(); // (a vblank tells then)
}

double SlotPace::Arrive(int64_t slot) {
	const double time = clock_.Arrived(static_cast<double>(slot), follows_, slots_);
	if (!std::exchange(follows_, true) || clock_.Interval() <= 0) needed_ = {};
	if (clock_.Late()) return time;
	if (clock_.Changed()) { // what the frames of another rate needed is not theirs
		needed_ = {};
		lag_    = 0;
	}
	needed_[frames_++ % needed_.size()] = static_cast<double>(slot) - time;
	const double needed                 = std::clamp(*std::max_element(needed_.begin(), needed_.end()), 0.0, 1.0);
	lag_                                = std::max(needed, lag_ - 0.02);
	return time + lag_ + kInside;
}

SlotPace::Pair SlotPace::Flip(double now, int64_t last) {
	const int64_t slot = Slot(now);
	const double  time = Arrive(slot), half = 0.5 * clock_.Interval();
	const int64_t first = std::max(slot, last + 1);
	if (clock_.Late()) return {kNone, first}; // at once
	const double ideal = time + late_;
	Pair          p;
	// The slot nearest to its time, or the one that carries the row on, `held` after the one before, as long as that is not much further off:
	// a time at the edge between two slots does not go to and fro.
	const auto slot_of = [first](double t, int64_t before, int64_t held) {
		const int64_t next = before + held;
		return held > 0 && next >= first && std::abs(t - static_cast<double>(next)) < kCarriesOn ? next : std::max(first, static_cast<int64_t>(std::llround(t)));
	};
	p.generated = slot_of(ideal, last, real_held_);
	p.real      = half > 0 ? slot_of(ideal + half, p.generated, generated_held_) : p.generated + 1;
	// No frame waits longer than half the game's interval and a vblank, which is as coarse as its flips come, behind the GPU's work.
	if (half > 0) p.real = std::min(p.real, std::max(first, slot + late_ + static_cast<int64_t>(std::floor(half + slots_ + 0.25))));
	real_held_  = p.generated - last;
	if (p.real <= p.generated) {
		p = {kNone, p.generated};
	} else {
		generated_held_ = p.real - p.generated;
	}
	return p;
}

void SlotPace::Done(double latency) {
	latency_.Done(latency);
	if (period_ <= 0) return;
	const double usual = latency_.Usual() + kTaken;
	const double until = lead_ > 0 ? lead_ : 0.5 * period_;
	const auto   slots = [&](double done) { return done <= until ? 0 : static_cast<int>(std::min(std::ceil((done - until) / period_), 2.0)); };
	if (slots(usual) > late_) late_ = slots(usual);
	if (slots(usual + 0.001) < late_) late_ = slots(usual + 0.001);
}

} // namespace Picture::FrameGen
