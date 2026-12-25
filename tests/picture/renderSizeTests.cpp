#include "graphics/picture/titles/renderSize.h"
#include "loader/renderModeTable.h"
#include "picture/check.h"

#include <cstring>
#include <set>

using namespace Picture;
using namespace Picture::Titles;

namespace {
constexpr Sizing kTable {.table = true};
constexpr Preset kSized[] = {Preset::Dlaa, Preset::UltraQuality, Preset::Quality, Preset::Balanced, Preset::Performance, Preset::UltraPerformance};

template <size_t N>
bool AreLevels(int target, const Sizing& sizing, const int (&levels)[N]) {
	for (size_t i = 0; i < N; i++) {
		if (LevelOfPreset(kSized[i], target, sizing) != levels[i]) return false;
	}
	return true;
}
Loader::RenderModeTable::Info Table(int w, int h, int cin_w = 0, int cin_h = 0) {
	Loader::RenderModeTable::Info t;
	t.status     = 1;
	t.width      = w;
	t.height     = h;
	t.cin_width  = cin_w;
	t.cin_height = cin_h;
	return t;
}
} // namespace

PICTURE_TEST(RenderSizeLevels) {
	CHECK((LevelSize(0) == Size {3840, 2160}) && (LevelSize(15) == Size {1920, 1080}) && (LevelSize(24) == Size {768, 432}));
	CHECK(LevelSize(-1) == Size {} && LevelSize(25) == Size {});
	for (int level = 1; level <= kLevelLowest; level++) CHECK(LevelOfSize(LevelSize(level)) == level);
	CHECK(LevelOfSize({3840, 2160}) == kNoLevel); // (not below 4K: an upscaler has nothing to do there)
	CHECK(LevelOfSize({1920, 1088}) == kNoLevel && LevelOfSize({1928, 1080}) == kNoLevel && LevelOfSize({640, 360}) == kNoLevel);
	CHECK(LevelOfSize({}) == kNoLevel && LevelOfSize({4096, 2304}) == kNoLevel);
	CHECK(LevelOfOutput(2160) == 0 && LevelOfOutput(1800) == 5 && LevelOfOutput(1440) == 10);
}

PICTURE_TEST(RenderSizePresets) {
	CHECK(AreLevels(2160, kTable, {0, 7, 10, 12, 15, 20}));
	CHECK(AreLevels(1440, kTable, {10, 15, 17, 18, 20, 23}));
	CHECK(AreLevels(1800, kTable, {5, 11, 13, 15, 17, 22}));
	for (const Preset none: {Preset::Dynamic, Preset::Custom}) CHECK(LevelOfPreset(none, 2160, kTable) == kNoLevel);
	for (const Preset p: kSized) CHECK(LevelOfPreset(p, 2160, {}) == kNoLevel); // nobody can set the size
	// A size from before the start keeps its plan's output, also when the upscaler has another.
	CHECK(AreLevels(1440, {.at_start = true}, {0, 7, 10, 12, 15, 20}));
	CHECK(AreLevels(2160, {.at_start = true, .plan_lines = 1440}, {10, 15, 17, 18, 20, 23}));
}

PICTURE_TEST(RenderSizePresetOfLevel) {
	for (const int target: {2160, 1800, 1440}) {
		std::set<int> levels;
		for (const Preset p: kSized) {
			const int level = LevelOfPreset(p, target, kTable);
			CHECK(levels.insert(level).second); // (each has a level of its own, so the way back is one)
			CHECK(PresetOfLevel(level, target, kTable) == p);
		}
	}
	CHECK(PresetOfLevel(11, 2160, kTable) == Preset::Custom && PresetOfLevel(15, 1440, kTable) == Preset::UltraQuality);
	CHECK(std::strcmp(PresetName(Preset::Dlaa), "DLAA (native)") == 0 && std::strcmp(PresetName(Preset::Count), "?") == 0);
}

PICTURE_TEST(RenderSizeTarget) {
	CHECK(TargetLines(true, 1440, 2160) == 1440 && TargetLines(true, 1800, 2160) == 1800);
	CHECK(TargetLines(true, 0, 2160) == 2160 && TargetLines(true, 900, 2160) == 2160); // not an output an upscaler has
	const Sizing for_1080 {.at_start = true, .plan_lines = 1080}; // 1080 only where the render size was fixed for it before the start
	CHECK(ReducedOutput(1080, for_1080) == 1080 && TargetLines(true, 1080, 2160) == 1080);
	CHECK(ReducedOutput(1080, {}) == 0 && ReducedOutput(1080, {.table = true}) == 0 && ReducedOutput(1080, {.at_start = true}) == 0);
	CHECK(ReducedOutput(1440, {}) == 1440 && ReducedOutput(1800, for_1080) == 1800 && ReducedOutput(900, for_1080) == 0);
	CHECK(TargetLines(false, 1440, 2160) == 2160);
	CHECK(TargetLines(true, 0, 1440) == 1440 && TargetLines(false, 1800, 1080) == 1080); // the game's own is not always 4K
}

PICTURE_TEST(RenderSizeWritten) {
	const auto why = [](const WrittenLevels& l, const char* part) { return std::strstr(l.why, part) != nullptr; };
	CHECK(why(LevelsWritten(false, false, Table(2560, 1440)), "no final composite"));
	CHECK(why(LevelsWritten(true, true, Table(2560, 1440)), "preset plan"));
	CHECK(why(LevelsWritten(true, false, Table(0, 0)), "wrote no render size"));
	CHECK(why(LevelsWritten(true, false, Table(0, 1440)), "wrote no render size") && why(LevelsWritten(true, false, Table(2560, 0)), "wrote no render size"));
	auto other = Table(2560, 1440);
	other.status = -1;
	CHECK(why(LevelsWritten(true, false, other), "wrote no render size"));

	auto all_modes       = Table(1920, 1080);
	all_modes.every_mode = true;
	const auto all       = LevelsWritten(true, false, all_modes);
	CHECK(all.first == 15 && all.second == kNoLevel && *all.why == 0);
	const auto one = LevelsWritten(true, false, Table(1920, 1080));
	CHECK(one.first == 15 && why(one, "Performance mode only"));
	const auto two = LevelsWritten(true, false, Table(1920, 1080, 2560, 1440));
	CHECK(two.first == 15 && two.second == 10 && *two.why == 0);
	const auto cinematic = LevelsWritten(true, false, Table(3840, 2160, 2560, 1440));
	CHECK(cinematic.first == kNoLevel && cinematic.second == 10 && why(cinematic, "only the Cinematic one"));
	const auto performance = LevelsWritten(true, false, Table(1920, 1080, 3840, 2160));
	CHECK(performance.first == 15 && performance.second == kNoLevel && why(performance, "that mode keeps"));
	const auto none = LevelsWritten(true, false, Table(3840, 2160));
	CHECK(none.first == kNoLevel && none.second == kNoLevel && why(none, "not a level below 4K"));
}

PICTURE_TEST(RenderSizeFollowsTheMode) {
	WrittenSize none({});
	CHECK(none.Now() == kNoLevel && !none.TwoModes() && !none.Follow(15) && none.Now() == kNoLevel);
	WrittenSize one({.first = 15});
	CHECK(one.Now() == 15 && !one.TwoModes() && !one.Follow(10) && !one.Follow(kNoLevel) && one.Now() == 15);
	WrittenSize cinematic({.second = 10});
	CHECK(!cinematic.TwoModes() && !cinematic.Follow(kNoLevel) && cinematic.Now() == 10);
	CHECK(WrittenSize({.second = 10}).Now() == 10 && !WrittenSize({.first = 10, .second = 10}).TwoModes());
	WrittenSize two({.first = 15, .second = 10});
	CHECK(two.TwoModes() && two.Now() == 15);
	CHECK(!two.Follow(15) && !two.Follow(12) && two.Now() == 15); // its own, and a size nobody wrote
	CHECK(two.Follow(10) && two.Now() == 10 && !two.Follow(10) && two.Follow(15));
}

PICTURE_TEST(RenderSizeRestart) {
	CHECK(RestartForSize(true, false, true) == 0 && RestartForSize(false, false, false) == 0);
	CHECK(RestartForSize(true, false, false) == 1 && RestartForSize(false, false, true) == 2);
	CHECK(RestartForSize(true, true, false) == 0 && RestartForSize(false, true, true) == 2);
}
