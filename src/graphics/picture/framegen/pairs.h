// Which two of the game's frames a picture may be made between, and why not.
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen {

// What a frame is, as far as a generator minds.
struct Look {
	Size        size;
	uint32_t    format   = 0; // the image's
	uint32_t    encoding = 0; // SDR or PQ, gamma or linear
	friend bool operator==(const Look&, const Look&) = default;
};

enum class Pairing : uint8_t {
	NoGenerator, // none that works at this cadence, or it is paused
	Alone,       // the frame after it is not here yet
	Unlike,      // another size, format or encoding
	NoGuides,    // the generator does not have the pair, and the second frame came without depth and motion (or they were used up)
	Held,        // the generator has it
	Follows,     // to be given to it: only the second frame is new
	StartsOver,  // to be given to it, both frames: it does not follow the pair before, whose history is dropped
};

struct PairFrame {
	uint64_t serial = 0; // which frame: the number it left the pool with, never 0. Not its address: the pool hands out the same object again.
	Look     look;
	bool     guides = false;
};

// The pair the generator holds, at the dynamic cadence. It gets every pair in order as soon as the second frame is here, whether a picture is
// wanted between them or not: optical flow and FSR's history need each frame.
class PairChain {
public:
	[[nodiscard]] Pairing Judge(bool generator, const PairFrame& a, const PairFrame* b) const {
		if (!generator) return Pairing::NoGenerator;
		if (b == nullptr) return Pairing::Alone;
		if (a.look != b->look) return Pairing::Unlike;
		if (first_ == a.serial && second_ == b->serial) return Pairing::Held;
		if (!b->guides) return Pairing::NoGuides;
		return second_ == a.serial ? Pairing::Follows : Pairing::StartsOver;
	}
	void Given(uint64_t a, uint64_t b) {
		first_  = a;
		second_ = b;
	}
	void Forget() { Given(0, 0); } // the generator refused the pair, or the frames are gone

private:
	uint64_t first_ = 0, second_ = 0; // 0: none
};

constexpr bool MustBeGiven(Pairing p) {
	return p == Pairing::Follows || p == Pairing::StartsOver;
}

} // namespace Picture::FrameGen
