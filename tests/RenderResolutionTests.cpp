// The Home menu's and Decky's "Render resolution" choice (loader/renderResolution.h): parsing, steps, the mapping onto
// Ghost of Yotei's level table and GTA VI's continuous scale, labels.
#include "loader/renderResolution.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
int g_failed = 0;
void Check(bool condition, const char* text, int line) {
	if (!condition) {
		std::fprintf(stderr, "RenderResolutionTests:%d: %s\n", line, text);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)
} // namespace

int main() {
	using namespace RenderResolution;
	// Parse / Key: only the offered values; anything else is no choice (the title default).
	CHECK(Parse(nullptr).kind == Kind::Default);
	CHECK(Parse("").kind == Kind::Default);
	CHECK(Parse("game").kind == Kind::Game);
	CHECK((Parse("scale:75") == Choice {Kind::Scale, 75}));
	CHECK((Parse("fixed:1440") == Choice {Kind::Fixed, 1440}));
	CHECK(Parse("scale:74").kind == Kind::Default);
	CHECK(Parse("fixed:1441").kind == Kind::Default);
	CHECK(Parse("fixed:1440p").kind == Kind::Default);
	CHECK(Parse("scale:").kind == Kind::Default);
	CHECK(Parse("Game").kind == Kind::Default);
	CHECK(Key(Choice {}).empty());
	CHECK(Key(Choice {Kind::Game, 0}) == "game");
	CHECK(Key(Choice {Kind::Scale, 67}) == "scale:67");
	CHECK(Key(Choice {Kind::Fixed, 1080}) == "fixed:1080");
	for (int s: kScaleSteps) CHECK(Parse(Key(Choice {Kind::Scale, s}).c_str()) == (Choice {Kind::Scale, s}));
	for (int h: kFixedHeights) CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));

	// The first row cycles Game -> Scale -> Fixed; the title default steps as Game.
	CHECK(StepKind(Kind::Game, 1) == Kind::Scale);
	CHECK(StepKind(Kind::Scale, 1) == Kind::Fixed);
	CHECK(StepKind(Kind::Fixed, 1) == Kind::Game);
	CHECK(StepKind(Kind::Game, -1) == Kind::Fixed);
	CHECK(StepKind(Kind::Default, 1) == Kind::Scale);

	// Limits and steps (largest first, no wrap).
	const auto gta_fixed = FixedHeights(1440);
	CHECK(gta_fixed.size() == 4 && gta_fixed.front() == 1440 && gta_fixed.back() == 720);
	const auto steps = ScaleSteps(100);
	CHECK(steps.front() == 100 && steps.back() == 50);
	CHECK(StepValue(steps, 75, 1) == 80);
	CHECK(StepValue(steps, 75, -1) == 67);
	CHECK(StepValue(steps, 100, 1) == 100);
	CHECK(StepValue(steps, 50, -1) == 50);
	CHECK(StepValue(steps, 70, 1) == 75); // a value between steps
	CHECK(StepValue(gta_fixed, 2160, -1) == 1440);
	CHECK(Snap(gta_fixed, 1500) == 1440);
	CHECK(Snap(gta_fixed, 500) == 720);
	CHECK(Snap(steps, 100) == 100);

	// Ghost of Yotei's grid: nearest level not above the asked height.
	CHECK(LevelForHeight(2160) == 0 && LevelForHeight(4000) == 0);
	CHECK(LevelForHeight(1800) == 5);
	CHECK(LevelForHeight(1440) == 10);
	CHECK(LevelForHeight(1439) == 11);
	CHECK(LevelForHeight(1350) == 12); // 1296, not 1368
	CHECK(LevelForHeight(720) == 20);
	CHECK(LevelForHeight(100) == kLevelLowest);
	for (int h: kFixedHeights) CHECK(LevelHeight(LevelForHeight(h)) == h);
	// Scale: a percent of the mode's best level, never above it nor the upscaler's target.
	CHECK(LevelFor(Choice {Kind::Scale, 75}, 5, 0) == LevelForHeight(1350)); // 75 % of 1800 = 1350 -> 1296
	CHECK(LevelFor(Choice {Kind::Scale, 100}, 5, 0) == 5);
	CHECK(LevelFor(Choice {Kind::Scale, 150}, 5, 0) == 5); // the mode's best is the top
	CHECK(LevelFor(Choice {Kind::Fixed, 2160}, 10, 0) == 10);
	CHECK(LevelFor(Choice {Kind::Fixed, 1080}, 10, 0) == 15);
	CHECK(LevelFor(Choice {Kind::Fixed, 2160}, -1, 10) == 10); // HLX at a 1440 output: not above the target
	CHECK(LevelFor(Choice {Kind::Scale, 50}, -1, 0) == 15);    // mode unknown: of 2160
	CHECK(LevelFor(Choice {Kind::Game, 0}, 5, 0) == -1);
	CHECK(LevelFor(Choice {}, 5, 0) == -1);

	// GTA VI's scale: Scale of the game's start scale, Fixed at the output, inside [0.2, max].
	const double q = 2.0 / 3.0;
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 75}, q, q, 2160), 2160) == 1080);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 90}, q, q, 2160), 2160) == 1296);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 1296}, q, q, 2160), 2160) == 1296);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 2160}, q, q, 2160), 2160) == 1440); // the memory plan's limit
	CHECK(HeightOf(ScaleFor(Choice {Kind::Game, 0}, q, q, 2160), 2160) == 1440);
	CHECK(HeightOf(ScaleFor(Choice {}, 0.5, q, 2160), 2160) == 1080);
	CHECK(ScaleFor(Choice {Kind::Fixed, 720}, q, q, 7200) >= 0.2);
	CHECK(MaxPercent(q, q) == 100);
	CHECK(MaxPercent(q, 0.7666667) == 115);
	CHECK(MaxPercent(0.5, q) == 133);

	// Labels.
	CHECK(DlssName(1440, 2160) != nullptr && std::string(DlssName(1440, 2160)) == "Quality");
	CHECK(std::string(DlssName(1080, 2160)) == "Performance");
	CHECK(std::string(DlssName(1296, 2160)) == "Balanced");
	CHECK(std::string(DlssName(1656, 2160)) == "Ultra Quality");
	CHECK(std::string(DlssName(720, 2160)) == "Ultra Performance");
	CHECK(std::string(DlssName(2160, 2160)) == "DLAA");
	CHECK(DlssName(1800, 2160) == nullptr);
	CHECK(DlssName(0, 2160) == nullptr);
	CHECK(ValueLabel(Choice {Kind::Scale, 75}, 1350, false, 0, nullptr) == "75 % \xc2\xb7 1350p");
	CHECK(ValueLabel(Choice {Kind::Fixed, 1440}, 1440, false, 1440, nullptr) == "1440p (PS5)");
	CHECK(ValueLabel(Choice {Kind::Fixed, 1440}, 1440, true, 0, "Quality") == "up to 1440p \xc2\xb7 Quality");
	CHECK(StatusLine("Quality RT", 1800, false, 1440, 1800, 1350) ==
	      "Game mode: Quality RT \xc2\xb7 PS5 renders 1800p (dynamic 1440-1800) \xc2\xb7 now 1350p");
	CHECK(StatusLine("", 1440, false, 0, 0, 1080) == "PS5 renders 1440p \xc2\xb7 now 1080p");
	CHECK(StatusLine("", 1800, true, 0, 0, 0) == "PS5 renders up to 1800p");
	CHECK(StatusLine("", 0, false, 1440, 1800, 1620) == "PS5 renders dynamic 1440-1800p \xc2\xb7 now 1620p");
	CHECK(StatusLine("", 0, false, 0, 0, 0).empty());

	if (g_failed != 0) {
		std::fprintf(stderr, "RenderResolutionTests: %d failed\n", g_failed);
		return 1;
	}
	std::printf("RenderResolutionTests: all passed\n");
	return 0;
}
