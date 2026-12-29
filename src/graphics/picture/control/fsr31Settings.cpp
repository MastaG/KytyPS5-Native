#include "graphics/picture/control/fsr31Settings.h"

#include <cstdlib>
#include <cstring>

namespace Picture::Control {

Upscale::Fsr31::Settings ParseFsr31Settings(const char* (*variable)(const char* name)) {
	const char* queue = variable("KYTY_FSR3_QUEUE");
	const char* half  = variable("KYTY_FSR3_FP16");
	const char* csv   = variable("KYTY_FSR3_TIMING_CSV");
	return {.graphics_queue = queue != nullptr && std::strcmp(queue, "graphics") == 0,
	        .half_precision = half == nullptr || half[0] != '0',
	        .timing_csv     = csv != nullptr ? csv : ""};
}

Upscale::Fsr31::Settings ReadFsr31Settings() {
	return ParseFsr31Settings([](const char* name) -> const char* { return std::getenv(name); });
}

} // namespace Picture::Control
