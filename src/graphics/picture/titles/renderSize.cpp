#include "graphics/picture/titles/renderSize.h"

#include "loader/renderModeTable.h"

#include <array>
#include <cmath>

namespace Picture::Titles {

namespace {
static_assert(kLevelLowest + kSizesBetween < 127); // (Control::PlayerChoices keeps a level in eight bits)

// The sizes between the steps that have a number.
class NumberedSizes {
public:
	// Its place, -1: it has none. `add`: it gets one then, while there are any.
	int PlaceOf(Size size, bool add) {
		const uint64_t wanted = static_cast<uint64_t>(size.w) << 32u | size.h;
		for (size_t i = 0; i < sizes_.size(); i++) {
			uint64_t has = sizes_[i].load(std::memory_order_acquire);
			if (has == 0 && (!add || sizes_[i].compare_exchange_strong(has, wanted, std::memory_order_acq_rel))) return add ? static_cast<int>(i) : -1;
			if (has == wanted) return static_cast<int>(i); // (also where another thread was faster with it)
		}
		return -1;
	}
	void               Use(bool on) { on_.store(on, std::memory_order_relaxed); }
	[[nodiscard]] bool Used() const { return on_.load(std::memory_order_relaxed); }
	[[nodiscard]] Size At(size_t place) const {
		const uint64_t size = sizes_[place].load(std::memory_order_acquire);
		return {static_cast<uint32_t>(size >> 32u), static_cast<uint32_t>(size)};
	}

private:
	std::atomic<bool>                                on_ {true};
	std::array<std::atomic<uint64_t>, kSizesBetween> sizes_ {}; // width << 32 | height; filled from the front, and never changed again
};
NumberedSizes& Numbered() { // (one for the whole program: a number means the same size to everybody who is handed a level)
	static constinit NumberedSizes sizes;
	return sizes;
}

int LevelOf(Size size, bool add) {
	if (size.w == 0 || size.h == 0 || size.h >= static_cast<uint32_t>(kFullLines)) return kNoLevel;
	const int level = LevelOfOutput(static_cast<int>(size.h));
	if (level <= kLevelLowest && LevelSize(level) == size) return level;
	if (!Numbered().Used()) return kNoLevel;
	const int between = Numbered().PlaceOf(size, add);
	if (between >= 0) return kLevelLowest + 1 + between;
	static FirstFew tell {1};
	if (add && tell()) LogJson("{\"event\":\"render_sizes_full\",\"size\":[%u,%u],\"kept\":%d}", size.w, size.h, kSizesBetween);
	return kNoLevel;
}
} // namespace

Size SizeBetween(int level) {
	const int i = level - kLevelLowest - 1;
	if (i < 0 || i >= kSizesBetween) return {};
	return Numbered().At(static_cast<size_t>(i));
}
int LevelOfSize(Size size) { return LevelOf(size, false); }
int LevelToSet(Size size) { return LevelOf(size, true); }
bool CanBeSet(Size size) {
	return LevelOfSize(size) != kNoLevel || (Numbered().Used() && size.w != 0 && size.h != 0 && size.h < static_cast<uint32_t>(kFullLines));
}
void NumberSizesBetween(bool on) { Numbered().Use(on); }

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

int TargetLines(bool kyty_upscaler, int output_h, int games_own) {
	return kyty_upscaler && ReducedOutput(output_h) != 0 ? output_h : games_own;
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
	const auto    level     = [](int w, int h) { return LevelToSet({static_cast<uint32_t>(w), static_cast<uint32_t>(h)}); };
	const bool    cinematic = table.cin_height > 0;
	WrittenLevels written;
	written.first  = level(table.width, table.height);
	written.second = cinematic ? level(table.cin_width, table.cin_height) : kNoLevel;
	if (written.first < 0 && written.second < 0) {
		written.why = "the written size is not below 4K";
	} else if (written.first < 0) {
		written.why = "the Performance size is not below 4K (only the Cinematic one is used)";
	} else if (cinematic && written.second < 0) {
		written.why = "the Cinematic size is not below 4K (that mode keeps the game's path)";
	} else if (!table.every_mode && !cinematic) {
		written.why = "Performance mode only (the Cinematic mode keeps the game's path)";
	}
	return written;
}

WrittenSize::WrittenSize(const WrittenLevels& levels): levels_(Packed(levels)), now_(levels.first >= 0 ? levels.first : levels.second) {}

void WrittenSize::Rewrite(const WrittenLevels& levels) {
	levels_.store(Packed(levels), std::memory_order_release);
	now_.store(levels.first >= 0 ? levels.first : levels.second, std::memory_order_release); // (in the other mode the next frame says so: Follow)
}
WrittenLevels WrittenSize::Levels() const {
	const uint32_t both = levels_.load(std::memory_order_acquire);
	return {.first = static_cast<int>(both >> 16u) - 1, .second = static_cast<int>(both & 0xffffu) - 1};
}
bool WrittenSize::TwoModes() const {
	const auto l = Levels();
	return l.first >= 0 && l.second >= 0 && l.first != l.second;
}
bool WrittenSize::Follow(int seen) {
	const auto l = Levels();
	if (!TwoModes() || (seen != l.first && seen != l.second)) return false;
	return now_.exchange(seen, std::memory_order_acq_rel) != seen;
}

int RestartForSize(bool plan_applied, bool players_own, bool kyty_upscaler) {
	if (plan_applied && players_own) return 0;
	return plan_applied && !kyty_upscaler ? 1 : !plan_applied && kyty_upscaler ? 2 : 0;
}

} // namespace Picture::Titles
