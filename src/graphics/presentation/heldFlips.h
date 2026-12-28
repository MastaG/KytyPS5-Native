// A title whose flips are held (Graphics::FrameGen::GameHeld) at a fixed refresh rate, where a flip is taken at a vblank. With VRR it is Vrr::FlipDue.
#pragma once
#include <cstdint>

namespace Libs::VideoOut {

// The time between two flips is kept on average: 22.2 ms (half of a 90 Hz display) are flips after 1, 1 and 2 of 60 vblanks a second.
class HeldFlips {
public:
	// `frame`: how long a frame stands at least, in vblanks of the title's; one or less: a flip at every vblank.
	[[nodiscard]] bool Due(uint64_t vblank, double frame) const { return frame <= kOne || static_cast<double>(vblank) >= due_ - 0.5; }
	void               Flipped(uint64_t vblank, double frame) {
		const auto at = static_cast<double>(vblank);
		due_          = frame <= kOne ? 0 : (at < due_ + 1 ? due_ : at) + frame; // (a late one is not made up for)
	}

private:
	static constexpr double kOne = 1.02; // (a display of 119 Hz)
	double                  due_ = 0;    // the vblank of the next flip
};

} // namespace Libs::VideoOut
