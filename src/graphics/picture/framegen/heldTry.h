// 2x with a program that makes its pictures too late (realFramePace.h, TooSlow): whether it would be fast enough if the game were held as it is for pictures (gameHold.h). Let
// go, the game can fill the GPU, and the program waits behind its next frame: then there are no pictures because the game is not held, and it is not held because there are none.
// So it is held for a few frames now and then, all of them are given to the program, and nobody sees its pictures. Each time costs the player those frames, so it ends with
// the answer.
#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace Picture::FrameGen {

class HeldTry {
public:
	enum class Says : uint8_t { Nothing, Fast, Slow };
	static constexpr int    kSettle = 2;  // so many flips before a picture says anything
	// A held game goes on at full speed until its finished frames wait in line for their flips: 6 to 70 flips on the BC-250 (PPSA38500). Until then the GPU is as full as
	// before, and a program that is late may be fast enough. It is free once the game's work was shorter than so much of the time between two flips.
	static constexpr double kFree = 0.95;
	static constexpr int    kAgree  = 2;  // pictures in a row that say the same
	static constexpr int    kLongest = 75; // flips, if they never do, or the GPU does not get free: that takes long only with a game that is hardly faster than the held one, and loses little
	static constexpr int    kOut     = 6;  // flips in a row that were slower than the held game's: no try (a loading screen). One of those alone is not held up by it, and ends nothing
	static constexpr double kWait = 2, kLongestWait = 160; // seconds to the next one, twice as long each time
	// Pictures that were in time for so long are back for good. Too slow again before that, the program is at the limit: the game is let go at once, and the waits go on growing,
	// or it would be held and let go every few seconds.
	static constexpr double kGood = 10; // (after half of it the wait is half as long: a moment that was too heavy, not the limit)

	// Once a flip while it is too slow, the `count`-th of the game's; the first comes at once, for the game is held then. `helps`: held, the game's frames would stand longer than
	// now. `work`: how long the GPU was at the game's work since the flip before; 0: not known. Whether it is held for this.
	bool Flip(double now, uint64_t count, bool helps, double work) {
		const double since = now - std::exchange(flip_, now);
		if (!within_) {
			within_ = true;
			again_  = back_ != 0 && now - back_ < kGood;
			if (again_) {
				if (now - back_ >= kGood / 2) wait_ = std::max(wait_ / 2, kWait);
				End(now);
			} else {
				at_   = now;
				wait_ = kWait;
			}
		}
		const bool next = count == std::exchange(count_, count) + 1;
		out_ = helps ? 0 : out_ + 1;
		if (on_ && out_ >= kOut) { // (nothing was learned: the waits do not grow for it)
			on_ = false;
			at_ = now + kWait;
		}
		if (on_ && ++held_ >= kLongest) End(now);
		if (!on_ && helps && now >= at_) {
			on_   = true;
			held_ = 0;
			Begin();
		} else if (on_ && !next) { // (GameHold has looked meanwhile, and the game was let go)
			Begin();
		} else if (on_) {
			if (++flips_ == kSettle) from_ = now;
			if (flips_ >= kSettle && (work <= 0 || work < kFree * since)) sure_ = std::min(sure_, now);
		}
		return on_;
	}
	// The picture for the flip at `flip` came, or will be later than it may (`fits`).
	Says Took(double flip, bool fits, double now) {
		if (!on_ || flip < from_) return Says::Nothing;
		fast_ = fits ? fast_ + 1 : 0;
		slow_ = fits || flip < sure_ ? 0 : slow_ + 1;
		if (fast_ >= kAgree) {
			Back(now);
			return Says::Fast;
		}
		if (slow_ < kAgree) return Says::Nothing;
		End(now);
		return Says::Slow;
	}
	// At the limit pictures come back with a try alone, not with one that nobody was held for.
	[[nodiscard]] bool Waits(double now) const { return within_ && again_ && now < at_; }
	// Pictures are made to be shown again, or there is nothing to try.
	void Back(double now) {
		if (!within_) return;
		within_ = on_ = false;
		back_   = now;
	}

private:
	void Begin() {
		flips_ = slow_ = fast_ = 0;
		from_ = sure_ = std::numeric_limits<double>::infinity();
	}
	void End(double now) {
		on_   = false;
		at_   = now + wait_;
		wait_ = std::min(2 * wait_, kLongestWait);
	}

	bool     within_ = false; // it is too slow, from the first Flip to Back
	bool     again_  = false; // ... and was not long ago
	bool     on_     = false;
	double   back_ = 0, at_ = 0, wait_ = kWait;
	uint64_t count_ = 0;
	int      out_  = 0;
	int      held_ = 0, flips_ = 0, slow_ = 0, fast_ = 0; // flips of this try, and since it began (anew)
	double   from_ = 0, sure_ = 0; // frames from here on count; ... also when they are late
	double   flip_ = 0;            // the last flip
};

} // namespace Picture::FrameGen
