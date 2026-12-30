// What HelixSR's frame generation is started with (control/helixSwitches fills it).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::FrameGen::Helix {

struct Settings {
	std::vector<std::string> command, environment; // of the program, whole; no command: `missing` says what is not there
	std::string              missing;
	std::string              socket, log; // the program makes both
	bool                     patient = true; // not with KYTY_HLX_FG_PATIENCE=0: a program that gives no answer in time is given up for a while only (Generator::HowEnded)
	bool                     full = false; // pictures of the frame's size are asked for, not of half of it
	// Told once, on a thread of the generator's: the width of the library's pictures and of the frames. 0: the library does not say.
	void (*made_at)(bool full, uint32_t made, uint32_t frame) = nullptr;
};

} // namespace Picture::FrameGen::Helix
