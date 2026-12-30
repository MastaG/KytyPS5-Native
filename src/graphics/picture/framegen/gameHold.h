// Fixed 2x beside what the display takes (its own rate, or a frame limit below it). Real frames go first: a game that reaches that rate by itself keeps all
// of them, and no pictures are made. One that does not is held at half of it where twice its own rate would be more: with a limit of 60 a game that could
// do 40 has 30, and 60 are shown. Below half of it nothing is held.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>
#include <utility>

namespace Picture::FrameGen {

// All times in seconds. `shortest`: the display's shortest frame.
class GameHold {
public:
	enum class Does : unsigned char {
		Makes, // pictures, and the game is held for them
		Idle,  // the game fills the display by itself
		Looks, // no pictures for a moment, and nothing is held: whether it would. No word to the player
	};
	// A game is not held longer than this for a frame: a display that takes fewer than 40 pictures a second would leave it less than 20.
	static constexpr double kLongest = 1.0 / 20;
	// So many flips in a row without a picture let it go: a menu, a film, a generator that is not there.
	static constexpr int    kLetGo   = 30;
	// Shortest frames that the game's own takes: it reaches the display's rate up to the first, and falls short of it from the second on. In between
	// it stays what it was. (With a limit of 60: 54.5 and 50 frames a second.)
	static constexpr double kReaches = 1.1, kFallsShort = 1.2;
	static constexpr int    kFlips   = 30; // so many in a row decide; at first, or when it was let go to see, the first mean does
	// How fast a held game could be is seen from how long the GPU is at each of its frames: up to a third more than while nothing is held (a slower clock, the
	// pictures made beside it). Under so many shortest frames the game is let go to see, after kWait, and after twice as long each time that it still falls
	// short, as one does that waits for its CPU. Over it, or where it is not known, it is far too slow, or has the GPU wait for the display: that is seen as
	// well, but seldom, for the look itself is a second of uneven pictures.
	static constexpr double kMayReach = 1.35;
	static constexpr double kWait = 10, kLongestWait = 160, kLongestSeldom = 640;
	static constexpr double kLook = 1; // ... which takes no longer than this

	// Whether two pictures a frame have a place.
	[[nodiscard]] static bool Fits(double shortest) { return 2 * shortest < kLongest + 1e-6; }

	// Once a flip. `work`: how long the GPU was at the game's work since the flip before (0: not known).
	Does Flip(double now, double shortest, double work) {
		if (shortest != shortest_) { // another frame limit: all is seen anew
			*this     = {};
			shortest_ = shortest;
		}
		const double before = std::exchange(at_[flips_ % at_.size()], now); // (the mean of the last thirty: at a fixed rate the flips come by whole vblanks)
		works_[flips_++ % works_.size()] = work;
		if (flips_ <= at_.size() || shortest <= 0) return looks_ ? Does::Looks : does_;
		const double own = (now - before) / static_cast<double>(at_.size()) / shortest;
		if (!known_) {
			Now(own < kFallsShort ? Does::Idle : Does::Makes, now); // (as when it was let go to see)
		} else if (does_ == Does::Idle) {
			row_ = own > kFallsShort ? row_ + 1 : 0;
			if (row_ >= (now - since_ < 2 ? 1 : kFlips)) {
				if (now - since_ >= 10) { // it had been fast enough
					wait_   = kWait;
					seldom_ = kLongestWait;
				} else if (far_) {
					seldom_ = std::min(2 * seldom_, kLongestSeldom);
				} else {
					wait_ = std::min(2 * wait_, kLongestWait);
				}
				Now(Does::Makes, now);
			}
		} else {
			const bool   held = Frame(shortest) > 0;
			const double mean = std::accumulate(works_.begin(), works_.end(), 0.0) / static_cast<double>(works_.size()) / shortest;
			const bool   far  = mean <= 0 || mean >= kMayReach;
			row_              = !held && own < kReaches ? row_ + 1 : 0;
			if (held ? now - since_ >= (far ? seldom_ : wait_) : row_ >= kFlips) {
				Now(Does::Idle, now);
				looks_ = held;
				far_   = far;
			}
		}
		if (does_ == Does::Makes || now - since_ > kLook) looks_ = false;
		return looks_ ? Does::Looks : does_;
	}

	void Made() { // a picture, for this flip
		holds_ = true;
		none_  = 0;
	}
	void LetGo() { holds_ = false; } // at once
	void None() {
		if (++none_ >= kLetGo) holds_ = false;
	}
	// How long each of the game's frames stands at least; 0: it is not held.
	[[nodiscard]] double Frame(double shortest) const { return known_ && does_ == Does::Makes && holds_ && shortest > 0 && Fits(shortest) ? 2 * shortest : 0; }

private:
	void Now(Does does, double now) {
		does_  = does;
		since_ = now;
		known_ = true;
		row_   = 0;
		flips_ = 0; // (what was before says nothing)
	}

	Does   does_     = Does::Makes;
	bool   looks_    = false;
	bool   known_    = false; // it was decided; before that pictures are made, and nothing is held
	double since_    = 0;
	int    row_      = 0;
	double wait_     = kWait;
	double seldom_   = kLongestWait;
	bool   far_      = false; // it was let go although it seemed far too slow
	double shortest_ = 0;
	std::array<double, 30> at_ {}, works_ {}; // the last flips, and the GPU's work for each
	size_t                 flips_ = 0;
	bool   holds_    = false;
	int    none_     = 0; // flips in a row
};

} // namespace Picture::FrameGen
