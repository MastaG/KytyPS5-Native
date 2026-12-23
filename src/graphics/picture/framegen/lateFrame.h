// Which of the game's frames is late: it came so long after the one before it that something was in its way, a dropped frame, a stutter, a cut. Such a
// frame is shown at once, no picture is made between it and the one before (its place in time was long ago), and the game's usual interval stays.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>

namespace Picture::FrameGen {

class LateFrame {
public:
	// A frame `gap` after the one before, where they usually come `interval` apart (0: not known), all in one unit; `grain`: how coarse the gap is known,
	// 0 or a vblank. More than two of eight that are late are the game's way (a slower rate, long and short frames in turn), and none is late then; but
	// one that is far too late, as while a game loads, only when three come in a row.
	bool Is(double gap, double interval, double grain) {
		const bool late = interval > 0 && gap > 1.4 * interval + grain;
		last_           = static_cast<uint8_t>(last_ << 1u | (late ? 1u : 0u));
		in_a_row_       = late ? in_a_row_ + 1 : 0;
		least_          = in_a_row_ > 1 ? std::min(least_, gap) : gap;
		return late && in_a_row_ <= 2 && (std::popcount(last_) <= 2 || gap > 2.5 * interval + grain);
	}
	// The interval that a frame which was not late leaves. Two estimates: the slow one, `learns` of the way to the gap, is steady; the mean of the last
	// five takes its place when it has come so far away from it that neither jitter nor how coarse the gaps are explains it: a lasting change is known
	// after five frames at most. At once where the game is much faster than it was, or for the third time in a row much slower (the shortest of those).
	[[nodiscard]] double Learned(double gap, double interval, double grain, double learns) {
		changed_ = true;
		if (in_a_row_ > 2) return Anew(least_);
		if (interval <= 0 || interval > 1.4 * gap + grain) return Anew(gap);
		gaps_[known_++ % gaps_.size()] = gap;
		const double mean              = std::accumulate(gaps_.begin(), gaps_.end(), 0.0) / static_cast<double>(gaps_.size());
		if (known_ >= gaps_.size() && std::abs(mean - interval) > 0.06 * interval + 0.22 * grain) return Anew(mean);
		changed_ = false;
		// (The first ones of a new rate: their mean, but not where a single gap is only known to a vblank.)
		if (grain == 0 && known_ < gaps_.size()) learns = std::max(learns, 1.0 / static_cast<double>(known_ + 1));
		return interval + learns * (gap - interval);
	}
	[[nodiscard]] bool Changed() const { return changed_; } // the last Learned was a new rate

private:
	double Anew(double interval) {
		known_ = 0;
		return interval;
	}

	uint8_t               last_     = 0; // a bit for each of the last eight
	int                   in_a_row_ = 0;
	double                least_    = 0; // the shortest gap of the late ones in a row
	std::array<double, 5> gaps_ {};      // the last ones that were not late
	size_t                known_   = 0;
	bool                  changed_ = false;
};

} // namespace Picture::FrameGen
