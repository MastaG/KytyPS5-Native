#include "graphics/picture/control/frameRateCap.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Picture::Control {

namespace {
constexpr int kCaps[] = {-1, kCapUnlocked, 0, kCap40, 1, 2}; // by option

// Unlocked where nothing lets a frame out between two vblanks: every vblank, and no more than a frame limit lets through.
int HeldFps(const DisplayState& disp) {
	const int fps = CapFps(disp.refresh_hz, 0);
	return disp.pictures_hz > 0 ? std::min(fps, disp.pictures_hz) : fps;
}
// What a cap counts as: Unlocked in a title's 120 Hz mode, and where it is held, is every vblank.
int CountsAs(int cap, const DisplayState& disp) {
	return cap == kCapUnlocked && disp.unlocked != Unlocked::Acts ? 0 : cap;
}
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

bool OffersUnlocked(const DisplayState& disp) {
	return disp.unlocked >= Unlocked::FrameLimit;
}

std::string UnlockedHeldBy(const DisplayState& disp) {
	switch (disp.unlocked) {
		case Unlocked::Screen: return "unlocked_screen";
		case Unlocked::Output: return "unlocked_output";
		case Unlocked::OwnRate: return "unlocked_own";
		case Unlocked::FrameLimit: return "unlocked_limit:" + std::to_string(HeldFps(disp));
		case Unlocked::FlipGroup: return "unlocked_group";
		case Unlocked::FrameGen: return "unlocked_framegen";
		case Unlocked::Acts: break;
	}
	return "";
}

int StepCap(int cap, int step, const DisplayState& disp) {
	const int count = static_cast<int>(std::size(kCaps));
	int       at    = CapOption(cap);
	do at = (at + (step < 0 ? count - 1 : 1)) % count;
	while ((kCaps[at] == kCap40 && !Offers40(disp)) || (kCaps[at] == kCapUnlocked && !OffersUnlocked(disp)));
	return kCaps[at];
}

int CapFps(int refresh_hz, int cap) {
	if (cap == kCap40) return 40;
	if (refresh_hz <= 0) return 0;
	const int hz = refresh_hz % 60 == 59 ? refresh_hz + 1 : refresh_hz;
	return static_cast<int>(std::lround(static_cast<double>(hz) / (std::clamp(cap, 0, 2) + 1)));
}

std::string CapLabel(int cap, const DisplayState& disp) {
	if (cap == kCapUnlocked && disp.unlocked == Unlocked::OwnRate) cap = 0;
	const std::string words = OptionLabel(RowKey::FpsCap, CapOption(cap));
	if (cap == kCapUnlocked) return disp.unlocked == Unlocked::Acts || disp.refresh_hz <= 0 ? words : words + " (now " + std::to_string(HeldFps(disp)) + " fps)";
	const int         fps   = CapFps(disp.refresh_hz, cap < 0 ? disp.own_cap : cap);
	if (Lacks40(cap, disp)) return words + " (now " + std::to_string(CapFps(disp.refresh_hz, disp.refresh_hz > 80 ? 2 : 1)) + " fps)";
	if (cap >= 0) return fps > 0 ? std::to_string(fps) + " fps" : words;
	return fps > 0 && disp.own_cap >= 0 ? words + " (" + std::to_string(fps) + " fps)" : words;
}

std::string CapDescription(const ImageSettings& s, const DisplayState& disp) {
	const int   option = CapOption(s.fps_cap == kCapUnlocked && disp.unlocked == Unlocked::OwnRate ? 0 : s.fps_cap);
	const bool  held   = s.fps_cap == kCapUnlocked && !UnlockedHeldBy(disp).empty() && disp.unlocked != Unlocked::OwnRate;
	std::string text   = disp.keeps_speed ? OptionKeepsSpeed(RowKey::FpsCap, option) : "";
	if (text.empty()) text = OptionDescription(RowKey::FpsCap, option);
	if (text.empty()) {
		text = disp.keeps_speed ? "The most frames a second." : RowDescription(RowKey::FpsCap);
	}
	if (held) text.clear();
	// Only without the pacing: a computed frame takes one refresh then and the game's own the next, for which its next one waits (DoubleCadence).
	const int cap = s.fps_cap < 0 ? disp.own_cap : CountsAs(s.fps_cap, disp);
	if (cap == 0 && IsDouble(s.framegen) && disp.game_waits && disp.refresh_hz > 0) {
		text += std::string(text.empty() ? "" : " ") + "With 2x the game draws at most " + std::to_string(CapFps(disp.refresh_hz, 1)) + ".";
	}
	return text;
}

} // namespace Picture::Control
