// What the generator needs from outside, set by its maker (presentation/window/frameGenFsr3.cpp): the guides of the game's frames, and whom to
// tell how it goes.
#pragma once
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/fsr3/settings.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <chrono>
#include <cstdint>
#include <functional>

namespace Picture::FrameGen::Fsr3 {

struct Front {
	GuideSource guides;
	void (*running)();            // to the player: frame generation works
	void (*off)(const char* why); // it does not, and why
	TellUnusable unusable;        // nothing can be made from this frame, and why
};

struct Setup {
	Settings                              settings;
	Front                                 front;
	std::chrono::steady_clock::time_point started;     // the emulator's start
	unsigned*                             frames_told; // frames described in the log so far, by any generator of this process
	Errands*                              errands;     // where what takes long is made
	std::function<bool(uint64_t)>         passed;      // whether the GPU is through this submission; any thread
};

} // namespace Picture::FrameGen::Fsr3
