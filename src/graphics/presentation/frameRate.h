// How many frames a second there are, from the times of the frames themselves: the intervals between them over the time from the first to the last. A count
// of the frames in a second of the clock is one off whenever that second begins or ends beside one of them: an even 60 would read 59 to 61.
//
// Not for several threads at once.
#pragma once
#include <chrono>
#include <cstdint>

namespace Libs::Graphics {

class FrameRate {
public:
	using Time = std::chrono::steady_clock::time_point;

	void Count(Time now) {
		if (from_ != Time {}) intervals_++;
		if (from_ == Time {}) from_ = now;
		last_ = now;
	}
	// Frames a second since the last Take; 0: there was no interval. For readings a second or so apart.
	double Take(Time now) {
		if (intervals_ == 0) {
			if (from_ != Time {} && now - from_ >= kStands) from_ = {}; // (it stands still: what comes next is measured from its own first frame)
			return 0.0;
		}
		// The next frame is long overdue: then the wait counts, or a game that has just stopped would be told by the frames before.
		const bool   overdue = (now - last_) * static_cast<int64_t>(intervals_) > (last_ - from_) * 2;
		const double seconds = std::chrono::duration<double>((overdue ? now : last_) - from_).count();
		const double rate    = seconds > 0.0 ? static_cast<double>(intervals_) / seconds : 0.0;
		from_                = last_;
		intervals_           = 0;
		return rate;
	}

private:
	static constexpr auto kStands = std::chrono::seconds(2);

	Time     from_ {}; // the frame from which it is measured; none yet
	Time     last_ {};
	uint32_t intervals_ = 0; // from there to `last_`
};

} // namespace Libs::Graphics
