// What is set for LSFG, as values: who makes the generator fills them (control/lsfgSwitches.h names the switch of each).
#pragma once
#include "graphics/picture/framegen/mako/settings.h"

#include <string>

namespace Picture::FrameGen::Lsfg {

struct Settings {
	std::string library;     // libkyty-lsfg.so; empty: there is none
	std::string dll;         // the user's Lossless.dll, which holds the model; empty: there is none
	bool        performance = true; // the Performance model; false: Quality
	// The size of its motion analysis against the frame, 0.25 to 1. With the Performance model at 0.5 a real frame of PPSA38500 took 1.8 ms longer at 4K,
	// with Quality at 1 4.8 ms, and nobody saw the difference in a slow turn (2026-12-18).
	float             flow   = 0.5F;
	bool              half   = true;  // 16-bit floats
	bool              timing = false; // the GPU's time for it, one line of the log every 300 frames
	Mako::HudSettings hud;            // for a title with a picture without its HUD
};

} // namespace Picture::FrameGen::Lsfg
