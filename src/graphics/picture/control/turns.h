// Diagnostic (KYTY_NATIVE_UPSCALER_AB): frames with Kyty's upscaler and with the game's in turns, to compare the two in one scene.
#pragma once
#include <cstdint>

namespace Picture::Control {

class Turns { // under the caller's lock
public:
	explicit Turns(double seconds): seconds_(seconds) {} // of one turn; 0: Kyty's always
	// Whether the frame at `now` (MonoSec) is Kyty's. A log line at the start of each turn. The first call starts the first turn.
	bool Ours(double now);

private:
	const double seconds_;
	double       start_ = -1;
	int64_t      turn_  = -1;
};

} // namespace Picture::Control
