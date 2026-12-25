// Whether the game still draws the last pass that the upscaler was made for. A title can have two, for SDR and for HDR, and the network is told of the
// colours once, when it is made: a scene in the other's colours is not for it, and once the game draws only that one it has to be made anew.
//
// Frames are told apart by their TAA. A game may draw both passes in one frame: that is no change, and nothing starts again for it.
#pragma once

namespace Picture::Adapters::Composite {

// Not synchronised: the frames' lock is held.
class OtherPass {
public:
	static constexpr unsigned kLasts = 3; // frames in a row

	// The TAA of the next frame runs.
	void NextFrame() {
		row_   = ours_ ? 0 : other_ ? row_ + 1 : row_;
		ours_  = false;
		other_ = false;
	}
	// A last pass is drawn: the one that the upscaler was made for, or the other one.
	void Drawn(bool other) { (other ? other_ : ours_) = true; }
	void Forget() { *this = {}; } // another upscaler comes

	[[nodiscard]] bool LastFrame() const { return row_ != 0; } // the last frame with a last pass had only the other one
	[[nodiscard]] bool Lasting() const { return row_ >= kLasts; }

private:
	unsigned row_  = 0;
	bool     ours_ = false, other_ = false; // since the last NextFrame
};

} // namespace Picture::Adapters::Composite
