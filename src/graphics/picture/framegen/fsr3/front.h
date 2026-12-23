// What the generator needs from outside, set by its maker (presentation/window/frameGen.cpp): the guides of the game's frames, what is known of
// the game, and whom to tell how it goes.
#pragma once
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/fsr3/settings.h"

#include <chrono>

namespace Picture::FrameGen::Fsr3 {

struct Front {
	// The guide sets (NativeUpscaler::FgTake, FgRelease, FgBufferFd): the newest complete set after boundary `after`, or `wanted`'s own when
	// that is not 0; every set taken goes back once. The buffer they are in: a new file descriptor, or -1 while there is none.
	bool (*take)(uint64_t after, Guides* out, uint64_t wanted);
	void (*release)(int set);
	int (*buffer_fd)(uint64_t* size, uint64_t* generation);

	uint32_t (*depth_flags)(); // the game's depth: bit 0 inverted, bit 1 infinite far plane. Asked at every frame: it can become known late
	bool (*has_hudless)();     // whether its frames can come without their HUD

	void (*running)();               // to the player: frame generation works
	void (*off)(const char* why);    // it does not, and why
};

struct Setup {
	Settings                              settings;
	Front                                 front;
	std::chrono::steady_clock::time_point started;     // the emulator's start
	unsigned*                             frames_told; // frames described in the log so far, by any generator of this process
};

} // namespace Picture::FrameGen::Fsr3
