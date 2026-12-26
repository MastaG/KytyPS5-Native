#include "graphics/picture/control/frameRateCap.h"

#include <algorithm>
#include <cmath>

namespace Picture::Control {

namespace {
int OptionOf(int cap) {
	return 1 + std::clamp(cap, -1, 2);
}
} // namespace

int CapFps(int refresh_hz, int cap) {
	if (refresh_hz <= 0) return 0;
	const int hz = refresh_hz % 60 == 59 ? refresh_hz + 1 : refresh_hz;
	return static_cast<int>(std::lround(static_cast<double>(hz) / (std::clamp(cap, 0, 2) + 1)));
}

std::string CapLabel(int cap, const DisplayState& disp) {
	const std::string words = OptionLabel(RowKey::FpsCap, OptionOf(cap));
	const int         fps   = CapFps(disp.refresh_hz, cap < 0 ? disp.own_cap : cap);
	if (cap >= 0) return fps > 0 ? std::to_string(fps) + " fps" : words;
	return fps > 0 && disp.own_cap >= 0 ? words + " (" + std::to_string(fps) + " fps)" : words;
}

std::string CapDescription(const ImageSettings& s, const DisplayState& disp) {
	std::string text = OptionDescription(RowKey::FpsCap, OptionOf(s.fps_cap));
	if (text.empty()) {
		text = disp.keeps_speed ? "The most frames per second the game may show. It keeps its normal speed above its own limit." : RowDescription(RowKey::FpsCap);
	}
	// Only without the pacing: a computed frame takes one refresh then and the game's own the next, for which its next one waits (DoubleCadence).
	const int cap = s.fps_cap < 0 ? disp.own_cap : s.fps_cap;
	if (cap == 0 && IsDouble(s.framegen) && disp.game_waits && disp.refresh_hz > 0) {
		text += " With frame generation at 2x the game itself draws at most " + std::to_string(CapFps(disp.refresh_hz, 1)) + ".";
	}
	return text;
}

} // namespace Picture::Control
