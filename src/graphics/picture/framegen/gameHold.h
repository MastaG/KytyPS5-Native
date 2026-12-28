// Fixed 2x beside what the display takes (its own rate, or a frame limit below it). Real frames go first: a game that reaches that rate by itself keeps all
// of them, and no pictures are made. One that does not is held at half of it where twice its own rate would be more: with a limit of 60 a game that could
// do 40 has 30, and 60 are shown. Below half of it nothing is held.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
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
	// How fast a held game could be cannot be seen: only how long its frames take from the flip before. Where that is under so many shortest frames it is let
	// go to see, after kWait, and after twice as long each time that it still falls short.
	static constexpr double kMayReach = 1.35;
	static constexpr double kWait = 10, kLongestWait = 160;
	static constexpr double kLook = 1; // ... which takes no longer than this

	// Whether two pictures a frame have a place.
	[[nodiscard]] static bool Fits(double shortest) { return 2 * shortest < kLongest + 1e-6; }

	// Once a flip. `work`: how long its frame took from when the game could begin it (0: not known).
	Does Flip(double now, double shortest, double work) {
		if (shortest != shortest_) { // another frame limit: all is seen anew
			*this     = {};
			shortest_ = shortest;
		}
		const double before = std::exchange(at_[flips_++ % at_.size()], now); // (the mean of the last thirty: at a fixed rate the flips come by whole vblanks)
		if (flips_ <= at_.size() || shortest <= 0) return looks_ ? Does::Looks : does_;
		const double own = (now - before) / static_cast<double>(at_.size()) / shortest;
		if (!known_) {
			Now(own < kFallsShort ? Does::Idle : Does::Makes, now); // (as when it was let go to see)
		} else if (does_ == Does::Idle) {
			row_ = own > kFallsShort ? row_ + 1 : 0;
			if (row_ >= (now - since_ < 2 ? 1 : kFlips)) {
				wait_ = now - since_ < 10 ? std::min(2 * wait_, kLongestWait) : kWait;
				Now(Does::Makes, now);
			}
		} else {
			const bool held = Frame(shortest) > 0;
			row_            = (held ? work > 0 && work < kMayReach * shortest : own < kReaches) ? row_ + 1 : 0;
			if (row_ >= kFlips && (!held || now - since_ >= wait_)) {
				Now(Does::Idle, now);
				looks_ = held;
			}
		}
		if (does_ == Does::Makes || now - since_ > kLook) looks_ = false;
		return looks_ ? Does::Looks : does_;
	}

	void Made() { // a picture, for this flip
		holds_ = true;
		none_  = 0;
	}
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
	double shortest_ = 0;
	std::array<double, 30> at_ {}; // the last flips
	size_t                 flips_ = 0;
	bool   holds_    = false;
	int    none_     = 0; // flips in a row
};

// How long the game's frames take, from when it could begin each: once the frame before was done and there was a buffer for this one, which a flip gives back.
// It is the last flip before the frame was done; a game can be three ahead. (A guess: a game may work on two frames at once.)
class GameWork {
public:
	// A frame was done at `ready` and is taken at `taken`; `least`: the title's own flip rate lets none stand shorter. 0: not known.
	double Frame(double ready, double taken, double least) {
		double buffer = 0;
		for (const double t: taken_) buffer = t < ready ? std::max(buffer, t) : buffer;
		const double work = ready_ > 0 && buffer > 0 ? ready - std::max(ready_, buffer) : 0;
		taken_[flips_++ % taken_.size()] = taken;
		ready_                           = ready;
		return work > 0 && work < 0.25 ? std::max(work, least) : 0;
	}

private:
	std::array<double, 4> taken_ {}; // the last flips
	size_t                flips_ = 0;
	double                ready_ = 0;
};

} // namespace Picture::FrameGen
