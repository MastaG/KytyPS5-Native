#include "graphics/picture/control/cadenceSwitches.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Picture::Control {

bool DynamicClockSmoothFrom(const char* value) {
	return value == nullptr || std::strcmp(value, "tick") != 0;
}

bool DynamicClockSmooth() {
	static const bool smooth = [] {
		const bool s = DynamicClockSmoothFrom(std::getenv("KYTY_FRAMEGEN_DYNAMIC_CLOCK"));
		if (!s) std::fprintf(stderr, "[frame generation] dynamic: the whole-tick content clock (KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick; unset: smooth)\n");
		return s;
	}();
	return smooth;
}

} // namespace Picture::Control
