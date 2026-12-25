// A game's numbers for a frame, made fit for a network. It carries a number that is not finite into its history, where it spreads and stays: the
// picture is gone until something resets it. So such a number does not leave Kyty.
//
// The frame is not left to the game's own upscaler instead: that would get the same number, from the same description. What stands in for it is
// the number the game gave last, which changes little from one frame to the next. There is no such thing for the jitter, which is another one each
// frame: none at all is wrong by half a render pixel at most, for this one frame. The history is not reset: a game that never fills a number in
// (many leave the pre-exposure out) would lose it at every frame.
#pragma once
#include <cmath>
#include <string>

#include "graphics/picture/upscale/frame.h"

namespace Picture::Upscale {

class UsableNumbers { // of one game; one thread
public:
	// Names what it had to replace, for the log: empty for nearly every frame.
	std::string Mend(FrameNumbers& n) {
		std::string replaced;
		const auto  mend = [&replaced](float& number, float& last, const char* name) {
			if (std::isfinite(number)) {
				last = number;
				return;
			}
			number = last;
			replaced += (replaced.empty() ? "" : " ") + std::string(name);
		};
		for (float& jitter: n.jitter) {
			float none = 0;
			mend(jitter, none, "jitter");
		}
		for (int i = 0; i < 2; i++) mend(n.motion_scale[i], motion_scale_[i], "motion_scale");
		mend(n.pre_exposure, pre_exposure_, "pre_exposure");
		mend(n.frame_ms, frame_ms_, "frame_ms");
		if (!std::isfinite(n.sharpness)) { // (it does not get into the history, but into this picture)
			float none = 0;
			n.sharpen  = 0;
			mend(n.sharpness, none, "sharpness");
		}
		return replaced; // (the camera's numbers: each server has its own where these cannot be ones)
	}

private:
	float motion_scale_[2] {}, pre_exposure_ = 1, frame_ms_ = 1000.0f / 60;
};

} // namespace Picture::Upscale
