#include "graphics/picture/titles/renderSize.h"

#include "loader/renderModeTable.h"

#include <cmath>

namespace Picture::Titles {

int LevelOfSize(Size size) {
	if (size.h == 0 || size.h >= static_cast<uint32_t>(kFullLines)) return kNoLevel;
	const int level = LevelOfOutput(static_cast<int>(size.h));
	return level <= kLevelLowest && LevelSize(level) == size ? level : kNoLevel;
}

const char* PresetName(Preset preset) {
	switch (preset) {
		case Preset::Dynamic: return "Dynamic (game)";
		case Preset::Dlaa: return "DLAA (native)";
		case Preset::UltraQuality: return "Ultra Quality";
		case Preset::Quality: return "Quality";
		case Preset::Balanced: return "Balanced";
		case Preset::Performance: return "Performance";
		case Preset::UltraPerformance: return "Ultra Performance";
		case Preset::Custom: return "Custom";
		case Preset::Count: break;
	}
	return "?";
}

int TargetLines(bool kyty_upscaler, int output_h) {
	return kyty_upscaler && (output_h == 1800 || output_h == 1440) ? output_h : kFullLines;
}

namespace {
double RatioOf(Preset preset) { // output height by render height; 0: the preset has none
	switch (preset) {
		case Preset::Dlaa: return 1.0;
		case Preset::UltraQuality: return 1.3;
		case Preset::Quality: return 1.5;
		case Preset::Balanced: return 1.7;
		case Preset::Performance: return 2.0;
		case Preset::UltraPerformance: return 3.0;
		default: return 0;
	}
}
// The nearest by ratio, and of two as near the larger size: 1.7 of 4K comes to 1296 lines (1.67), not to 1224 (1.76).
int NearestLevel(double ratio, int target_lines) {
	int    best = LevelOfOutput(target_lines); // (nothing larger than the target)
	double off  = 1e9;
	for (int level = best; level <= kLevelLowest; level++) {
		const double distance = std::fabs(std::log(static_cast<double>(target_lines) / LevelSize(level).h / ratio));
		if (distance < off - 1e-9) {
			off  = distance;
			best = level;
		}
	}
	return best;
}
} // namespace

int LevelOfPreset(Preset preset, int target_lines, const Sizing& sizing) {
	const double ratio = RatioOf(preset);
	if (ratio == 0 || !sizing.Known()) return kNoLevel;
	// A size set before the start is relative to the output of its plan, whatever output the upscaler has now.
	return NearestLevel(ratio, sizing.at_start ? sizing.plan_lines : target_lines);
}

Preset PresetOfLevel(int level, int target_lines, const Sizing& sizing) {
	for (int p = static_cast<int>(Preset::Dlaa); p < static_cast<int>(Preset::Custom); p++) {
		if (LevelOfPreset(static_cast<Preset>(p), target_lines, sizing) == level) return static_cast<Preset>(p);
	}
	return Preset::Custom;
}

WrittenLevels LevelsWritten(bool last_pass, bool start_plan, const Loader::RenderModeTable::Info& table) {
	if (!last_pass) return {.why = "the profile has no final composite"};
	if (start_plan) return {.why = "a startup render preset plan decides the render size"};
	if (table.status != 1 || table.height <= 0 || table.width <= 0) return {.why = "the render mode table wrote no render size at this start"};
	const auto    level     = [](int w, int h) { return LevelOfSize({static_cast<uint32_t>(w), static_cast<uint32_t>(h)}); };
	const bool    cinematic = table.cin_height > 0;
	WrittenLevels written;
	written.first  = level(table.width, table.height);
	written.second = cinematic ? level(table.cin_width, table.cin_height) : kNoLevel;
	if (written.first < 0 && written.second < 0) {
		written.why = "the written size is not a level below 4K";
	} else if (written.first < 0) {
		written.why = "the Performance size is not a level below 4K (only the Cinematic one is used)";
	} else if (cinematic && written.second < 0) {
		written.why = "the Cinematic size is not a level below 4K (that mode keeps the game's path)";
	} else if (!table.every_mode && !cinematic) {
		written.why = "Performance mode only (the Cinematic mode keeps the game's path)";
	}
	return written;
}

WrittenSize::WrittenSize(const WrittenLevels& levels): levels_(levels), now_(levels.first >= 0 ? levels.first : levels.second) {}

bool WrittenSize::TwoModes() const {
	return levels_.first >= 0 && levels_.second >= 0 && levels_.first != levels_.second;
}
bool WrittenSize::Follow(int seen) {
	if (!TwoModes() || (seen != levels_.first && seen != levels_.second)) return false;
	return now_.exchange(seen, std::memory_order_acq_rel) != seen;
}

int RestartForSize(bool plan_applied, bool players_own, bool kyty_upscaler) {
	if (plan_applied && players_own) return 0;
	return plan_applied && !kyty_upscaler ? 1 : !plan_applied && kyty_upscaler ? 2 : 0;
}

} // namespace Picture::Titles
