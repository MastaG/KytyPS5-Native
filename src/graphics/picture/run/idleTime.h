// Whether the upscaler gets frames of the game's at all, once it runs or a frame could start it. Its server is up and answers when it is asked: that no frame
// comes any more only the game's flips can show, which go on without it.
#pragma once
#include <atomic>
#include <cstdint>

namespace Picture::Run {

// RECORD tells of the frames, MARK of the flips; any thread asks. Each value is a hint by itself: a look between two of them is one frame off at most.
class IdleTime {
public:
	// The upscaler gets a frame, or none runs that could.
	void Taken() {
		if (flips_.load(std::memory_order_relaxed) != 0) flips_.store(0, std::memory_order_relaxed);
		if (asked_.load(std::memory_order_relaxed) != 0) asked_.store(0, std::memory_order_relaxed);
	}
	// The game has run a pass that asks for upscaling. With Taken behind it, it was the frame's.
	void Asked() { asked_.fetch_add(1, std::memory_order_relaxed); }
	void Flip(double now, bool runs) {
		if (runs != runs_.exchange(runs, std::memory_order_relaxed)) Taken(); // (what went before a start does not count for the run)
		if (flips_.fetch_add(1, std::memory_order_relaxed) == 0) since_.store(now, std::memory_order_relaxed);
	}

	struct Answer {
		double   seconds = 0; // for how long the game has shown pictures without the upscaler; 0: it gets frames, or the game stands still
		uint32_t flips = 0, asked = 0;
		// The game does ask for upscaling, but nothing comes of it. Else none of its passes was seen: a menu without a 3D scene, or a scene that Kyty does not know.
		[[nodiscard]] bool Refused() const { return asked * 2 >= flips; }
	};
	[[nodiscard]] Answer Now(double now) const {
		const uint32_t flips = flips_.load(std::memory_order_relaxed);
		if (flips < kSomeFlips) return {};
		return {now - since_.load(std::memory_order_relaxed), flips, asked_.load(std::memory_order_relaxed)};
	}

private:
	static constexpr uint32_t kSomeFlips = 60; // (a game that is paused under Kyty's menu flips no more)

	std::atomic<uint32_t> flips_ {0}, asked_ {0}; // since the last frame that was taken
	std::atomic<double>   since_ {0};             // the first of these flips
	std::atomic<bool>     runs_ {false};          // at the last flip
};

// For how long the game has been running a pass of its own, frame after frame. RECORD tells of it; any thread asks.
class RunsFor {
public:
	void Seen(double now) {
		if (now - last_.exchange(now, std::memory_order_relaxed) > kGap) since_.store(now, std::memory_order_relaxed);
	}
	[[nodiscard]] double Seconds(double now) const { // 0: it does not run now
		const double last = last_.load(std::memory_order_relaxed);
		return now - last > kGap ? 0 : last - since_.load(std::memory_order_relaxed);
	}

private:
	static constexpr double kGap = 1.0;

	std::atomic<double> last_ {-1e9}, since_ {0};
};

} // namespace Picture::Run
