// When the pass capture (nativePassCapture.h) has a window open. The game's flips drive it, not the passes the translator sees: a title
// whose buffers run as it wrote them has none, and its window has to open all the same for the translator to be given them.
// No lock: its owner has one.
#pragma once
#include <algorithm>
#include <cstdint>

namespace NativePassCapture {

class CaptureClock {
public:
	struct Rules {
		double   start = 45, every = 20; // seconds from the first flip to the first window, and from one to the next
		int      windows  = 4;
		uint32_t frames   = 6; // flips a window lasts,
		double   max_secs = 4; // or this long where fewer come,
		uint64_t max_records = 200000; // or this many passes
	};
	enum class Event { None, Opened, Closed };

	explicit CaptureClock(const Rules& rules): rules_(rules) {}

	// A flip on one of the paths that report them. Each path counts on its own and the busiest one gives the frame's number: a flip that two
	// paths report is one, and a path that is used only at the start does not stop the count.
	Event Flip(int path, double now) {
		flips_ = std::max(flips_, ++paths_[path & 7]);
		if (first_ < 0) first_ = now;
		if (open_) return flips_ - at_open_ >= rules_.frames ? Close() : Passed(now);
		if (next_ >= rules_.windows || now < first_ + rules_.start + next_ * rules_.every) return Event::None;
		open_    = true;
		window_  = next_++;
		since_   = now;
		at_open_ = flips_;
		records_ = 0;
		return Event::Opened;
	}
	// No flip, but time goes on.
	Event Passed(double now) { return open_ && (now - since_ >= rules_.max_secs || records_ >= rules_.max_records) ? Close() : Event::None; }
	void  Record() { records_++; }

	[[nodiscard]] bool     Open() const { return open_; }
	[[nodiscard]] int      Window() const { return window_; }                // the open one, or the last
	[[nodiscard]] uint32_t Frame() const { return flips_ - at_open_; }       // since it opened
	[[nodiscard]] uint64_t Records() const { return records_; }              // in it
	[[nodiscard]] double   Seconds(double now) const { return now - first_; } // since the first flip

private:
	Event Close() {
		open_ = false;
		return Event::Closed;
	}
	Rules    rules_;
	uint32_t paths_[8] {}, flips_ = 0, at_open_ = 0;
	double   first_ = -1, since_ = 0;
	int      window_ = -1, next_ = 0;
	uint64_t records_ = 0;
	bool     open_    = false;
};

} // namespace NativePassCapture
