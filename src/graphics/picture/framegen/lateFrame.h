// Which of the game's frames is late: it came so long after the one before it that something was in its way, a dropped frame, a stutter, a cut. Such a
// frame is shown at once, no picture is made between it and the one before (its place in time was long ago), and the game's usual interval stays.
#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>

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
	// The interval that a frame which was not late leaves: `learns` of the way to its gap; at once where the game is much faster than it was, or for the
	// third time in a row much slower: the shortest of those then.
	[[nodiscard]] double Learned(double gap, double interval, double grain, double learns) const {
		if (in_a_row_ > 2) return least_;
		const bool jump = interval <= 0 || interval > 1.4 * gap + grain;
		return jump ? gap : interval + learns * (gap - interval);
	}

private:
	uint8_t last_     = 0; // a bit for each of the last eight
	int     in_a_row_ = 0;
	double  least_    = 0; // the shortest gap of the late ones in a row
};

} // namespace Picture::FrameGen
