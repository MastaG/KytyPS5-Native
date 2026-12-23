// Whether the upscaler has missed a frame since the last one it got. Motion vectors lead to the frame before; when that one was somebody else's the
// upscaler's history is of an older picture, and has to begin anew.
#pragma once
#include <utility>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters {

// A game can run its TAA's shader for another image as well. Taken for the scene's, such a run would be a missed frame between any two, and an upscaler
// without a history is worse than one with a short smear. So a gap that comes each time is not believed any more, until there was none.
class BelievedGap {
public:
	static constexpr unsigned kEachTime = 8;
	bool Of(bool gap) { // before the frame that the upscaler gets now
		row_ = gap ? row_ + 1 : 0;
		return gap && row_ <= kEachTime;
	}

private:
	unsigned row_ = 0;
};

// For the passes that are replaced in place. (A last pass is told by its TAA's count, composite/handover.h; a packet by its number, pssr/packetRoute.h.)
// Not synchronised: the frames' lock is held.
class MissedFrames {
public:
	// A run that the upscaler does not get, though it is up. {}: that size is not known. One with neither of the two sizes of the scene is another image's.
	void Missed(Size render, Size output) {
		const bool unknown = render == Size {} || render_ == Size {};
		missed_            = missed_ || unknown || render == render_ || (output != Size {} && output == output_);
	}
	// The upscaler gets this one. True: it begins a new history.
	bool Taken(Size render, Size output) {
		render_ = render;
		output_ = output;
		return gaps_.Of(std::exchange(missed_, false));
	}

private:
	Size        render_, output_; // of the last one it got
	bool        missed_ = false;
	BelievedGap gaps_;
};

} // namespace Picture::Adapters
