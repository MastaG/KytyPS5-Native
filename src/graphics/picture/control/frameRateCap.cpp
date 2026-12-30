#include "graphics/picture/control/frameRateCap.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Picture::Control {

namespace {
constexpr int kCaps[] = {-1, 0, kCap40, 1, 2}; // by option
} // namespace

int CapOption(int cap) {
	const auto* at = std::find(std::begin(kCaps), std::end(kCaps), cap);
	return at != std::end(kCaps) ? static_cast<int>(at - std::begin(kCaps)) : 0;
}

int CapAt(int option) {
	return kCaps[std::clamp(option, 0, static_cast<int>(std::size(kCaps)) - 1)];
}

bool Offers40(const DisplayState& disp) {
	return disp.takes_40 && disp.refresh_hz < 119;
}

bool Lacks40(int cap, const DisplayState& disp) {
	return cap == kCap40 && !disp.takes_40 && disp.refresh_hz > 0 && disp.refresh_hz < 119;
}

int StepCap(int cap, int step, const DisplayState& disp) {
	const int count = static_cast<int>(std::size(kCaps));
	int       at    = CapOption(cap);
	do at = (at + (step < 0 ? count - 1 : 1)) % count;
	while (kCaps[at] == kCap40 && !Offers40(disp));
	return kCaps[at];
}

int CapFps(int refresh_hz, int cap) {
	if (cap == kCap40) return 40;
	if (refresh_hz <= 0) return 0;
	const int hz = refresh_hz % 60 == 59 ? refresh_hz + 1 : refresh_hz;
	return static_cast<int>(std::lround(static_cast<double>(hz) / (std::clamp(cap, 0, 2) + 1)));
}

std::string CapLabel(int cap, const DisplayState& disp) {
	if (cap == kCapUnlocked) return "Unlocked";
	const std::string words = OptionLabel(RowKey::FpsCap, CapOption(cap));
	const int         fps   = CapFps(disp.refresh_hz, cap < 0 ? disp.own_cap : cap);
	if (Lacks40(cap, disp)) return words + " (now " + std::to_string(CapFps(disp.refresh_hz, disp.refresh_hz > 80 ? 2 : 1)) + " fps)";
	if (cap >= 0) return fps > 0 ? std::to_string(fps) + " fps" : words;
	return fps > 0 && disp.own_cap >= 0 ? words + " (" + std::to_string(fps) + " fps)" : words;
}

std::string CapDescription(const ImageSettings& s, const DisplayState& disp) {
	std::string text = s.fps_cap == kCapUnlocked ? "" : OptionDescription(RowKey::FpsCap, CapOption(s.fps_cap));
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
