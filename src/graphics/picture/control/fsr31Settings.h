// The switches of Kyty's own FSR 3.1 upscaler, KYTY_FSR3_QUEUE, KYTY_FSR3_FP16 and KYTY_FSR3_TIMING_CSV, as its settings.
#pragma once
#include "graphics/picture/upscale/fsr31/settings.h"

namespace Picture::Control {

Upscale::Fsr31::Settings ReadFsr31Settings(); // from this process's environment

// The same from any set of variables; `variable` gives null for one that is not set.
Upscale::Fsr31::Settings ParseFsr31Settings(const char* (*variable)(const char* name));

} // namespace Picture::Control
