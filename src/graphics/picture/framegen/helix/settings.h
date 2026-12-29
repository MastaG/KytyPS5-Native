// What HelixSR's frame generation is started with (control/helixSwitches fills it).
#pragma once
#include <string>
#include <vector>

namespace Picture::FrameGen::Helix {

struct Settings {
	std::vector<std::string> command, environment; // of the program, whole; no command: `missing` says what is not there
	std::string              missing;
	std::string              socket, log; // the program makes both
};

} // namespace Picture::FrameGen::Helix
