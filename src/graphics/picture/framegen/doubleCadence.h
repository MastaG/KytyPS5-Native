// Fixed 2x: a flip shows the generated picture, and the vblank after it the real one.
#pragma once
#include <cstdint>

namespace Picture::FrameGen {

class DoubleCadence {
public:
	enum class Next : uint8_t {
		Nothing,
		Again, // the picture on screen once more
		Real,  // the real frame the generated one went ahead of
	};

	// So many flips in a row are held back for a generator that makes nothing: a second of a game at half of 60 Hz.
	static constexpr int kHeldBack = 30;

	void Generated() {
		next_     = Next::Real;
		unpaired_ = 0;
	}
	// The flip's frame could not be paired (no guides yet, the first of a history) and is on screen itself. It is shown for two vblanks all the
	// same: the game keeps to half the refresh rate, and its frames are paired from then on. When that does not come true (a generator that has
	// failed, a scene without guides), the game gets its own rate back, until a picture is made again.
	void Unpaired() {
		if (unpaired_ < kHeldBack) {
			unpaired_++;
			next_ = Next::Again;
		}
	}
	void RealGone() { // shown some other way, or given up
		if (next_ == Next::Real) next_ = Next::Nothing;
	}

	[[nodiscard]] bool HoldsReal() const { return next_ == Next::Real; }
	// At the vblank after the flip, or at the next flip if that comes first: what is due, once.
	Next Take(bool something_on_screen) {
		const Next due = next_;
		next_          = Next::Nothing;
		return due == Next::Again && !something_on_screen ? Next::Nothing : due;
	}

private:
	Next next_     = Next::Nothing;
	int  unpaired_ = 0; // flips in a row
};

} // namespace Picture::FrameGen
