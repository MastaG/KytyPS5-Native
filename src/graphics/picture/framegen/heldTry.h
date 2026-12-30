// 2x with a program that makes its pictures too late (realFramePace.h, TooSlow): whether it would be fast enough if the game were held as it is for pictures (gameHold.h). Let
// go, the game can fill the GPU, and the program waits behind its next frame: then there are no pictures because the game is not held, and it is not held because there are none.
// So it is held for a few frames now and then, all of them are given to the program, and nobody sees its pictures. Each time costs the player those frames, so it ends with
// the answer.
#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>

namespace Picture::FrameGen {

class HeldTry {
public:
	enum class Says : uint8_t { Nothing, Fast, Slow };
	static constexpr int    kSettle = 2;  // so many flips, and the frames from before are out of the GPU
	static constexpr int    kAgree  = 2;  // pictures in a row that say the same
	static constexpr int    kLongest = 20; // flips, if they never do
	static constexpr double kWait = 2, kLongestWait = 160; // seconds to the next one, twice as long each time

	// Once a flip while it is too slow; the first comes at once, for the game is held then. `helps`: held, the game's frames would stand longer than now. Whether it is held for this.
	bool Flip(double now, bool helps) {
		if (!begun_) {
			begun_ = true;
			at_    = now;
			wait_  = kWait;
		}
		if (on_) {
			if (!helps || ++flips_ >= kLongest) End(now);
		} else if (helps && now >= at_) {
			on_    = true;
			flips_ = slow_ = fast_ = 0;
			from_  = std::numeric_limits<double>::infinity();
		}
		if (on_ && flips_ == kSettle) from_ = now;
		return on_;
	}
	// The picture for the flip at `flip` came, or will be later than it may (`fits`).
	Says Took(double flip, bool fits, double now) {
		if (!on_ || flip < from_) return Says::Nothing;
		slow_ = fits ? 0 : slow_ + 1;
		fast_ = fits ? fast_ + 1 : 0;
		if (fast_ >= kAgree) return Says::Fast;
		if (slow_ < kAgree) return Says::Nothing;
		End(now);
		return Says::Slow;
	}
	void Over() { begun_ = on_ = false; } // its pictures are shown again

private:
	void End(double now) {
		on_   = false;
		at_   = now + wait_;
		wait_ = std::min(2 * wait_, kLongestWait);
	}

	bool   begun_ = false, on_ = false;
	double at_ = 0, wait_ = kWait;
	int    flips_ = 0, slow_ = 0, fast_ = 0;
	double from_ = 0; // frames from here on count
};

} // namespace Picture::FrameGen
