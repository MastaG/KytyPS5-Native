// A plain frame (no frame generation) of a title whose vblank lasts several refreshes of the display, at a fixed refresh rate: whether it goes out at the
// last refresh before the title's vblank at which its flip is done. A frame that missed its vblank by a little is then on the screen one refresh later, not
// two (60 vblanks on 120 Hz). What the title is told does not change: the flip is done, and reported, at its vblank.
//
// Only a frame that comes late begins this: one whose flip was due a vblank ago. The ones behind it go out early too while they are ready in time, so that
// each stands as long as the game means it to; the first that is not goes out at its vblank. A title whose flips have been the same number of vblanks apart
// for a while is left at its vblanks: its frames get ready at any time in between, and would come early or not by chance.
#pragma once

#include <cstdint>

namespace Libs::VideoOut {

class EarlyFrame {
public:
	// `since`: the vblanks from the last flip to the next vblank. `flip_rate`: the title's; its flips are at least one more than that apart.
	[[nodiscard]] bool May(uint64_t since, int flip_rate) const {
		const uint64_t least = static_cast<uint64_t>(flip_rate) + 1;
		return early_ ? since >= least : since > least && (same_ < kSteady || since > interval_);
	}
	// A flip was done, `since` vblanks after the one before; `early`: its frame had been shown.
	void Flipped(uint64_t since, bool early) {
		same_     = since == interval_ ? same_ + 1 : 0;
		interval_ = since;
		early_    = early;
	}

private:
	static constexpr uint32_t kSteady = 16;

	uint64_t interval_ = 0;
	uint32_t same_     = 0; // flips in a row that far apart, after the first
	bool     early_    = false;
};

} // namespace Libs::VideoOut
