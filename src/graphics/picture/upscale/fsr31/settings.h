// How the FSR 3.1 server runs, as its maker sets it; the values here are the ones without any switch. control/fsr31Settings reads them from
// the environment.
#pragma once
#include <string>

namespace Picture::Upscale::Fsr31 {

struct Settings {
	// Its work goes to the queue family with graphics, where it waits behind the game's own (1.1 to 1.3 ms a frame, measured with the helper), in
	// place of one with compute alone.
	bool graphics_queue = false;
	// AMD's 16-bit floats in the pass that puts the picture together (accumulate); the others have none that work.
	bool half_precision = true;
	// Diagnostic: a file that gets a line for each frame, with what it cost. Empty: none.
	std::string timing_csv;
};

} // namespace Picture::Upscale::Fsr31
