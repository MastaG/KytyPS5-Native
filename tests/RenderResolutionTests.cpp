// The Home menu's and Decky's "Render resolution" choice (loader/renderResolution.h): parsing, steps, the mapping onto
// Ghost of Yotei's level table and PPSA38500's continuous scale, labels.
#include "loader/liveRenderScale.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderFixedTier.h"
#include "loader/renderResolution.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {
int g_failed = 0;
void Check(bool condition, const char* text, int line) {
	if (!condition) {
		std::fprintf(stderr, "RenderResolutionTests:%d: %s\n", line, text);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)

// loader/liveRenderScale.h: the code that Kyty puts its stub in is known by every byte and by the flag that it reads.
void TestFrameCheck() {
	using Loader::LiveRenderScale::IsFrameCheck;
	constexpr uint64_t kAt = 0x8bd27a5, kFlag = 0xe3bdd40; // (the flag is 0x57eb58e behind the compare's end)
	const uint8_t      code[] = {0x41, 0xf6, 0xc6, 0x01, 0x75, 0x1d, 0x80, 0x3d, 0x8e, 0xb5, 0x7e, 0x05, 0x00, 0x75, 0x14};
	static_assert(sizeof(code) == Loader::LiveRenderScale::kFrameCheckBytes);
	CHECK(IsFrameCheck(code, kAt, kFlag));
	CHECK(IsFrameCheck(code, kAt + 0x7f0000000000, kFlag + 0x7f0000000000)); // (wherever the game is loaded)
	CHECK(!IsFrameCheck(code, kAt, kFlag + 1) && !IsFrameCheck(code, kAt + 1, kFlag));
	for (size_t i = 0; i < sizeof(code); i++) {
		uint8_t other[sizeof(code)];
		std::copy(std::begin(code), std::end(code), other);
		other[i] ^= 1;
		CHECK(!IsFrameCheck(other, kAt, kFlag));
	}
}

// loader/renderFixedTier.h: the executable is the known one with each of its shipped start plans applied too, and the plan's height is read
// from the code it leaves.
void TestTierCodeWithPlans() {
	using namespace Loader::RenderFixedTier;
	const uint32_t       heights[5] = {1080, 1368, 1368, 1872, 2160};
	std::vector<uint8_t> shipped(kHeights + sizeof(heights));
	std::copy(std::begin(kSelectBytes), std::end(kSelectBytes), shipped.begin() + kSelect);
	std::memcpy(shipped.data() + kHeights, heights, sizeof(heights));
	CHECK(ReadCode(shipped.data(), shipped.size()).known && ReadCode(shipped.data(), shipped.size()).plan_h == 0);
	CHECK(!ReadCode(shipped.data(), shipped.size() - 1).known && !ReadCode(shipped.data(), 0).known);

	const auto bytes = [](const nlohmann::json& hex) {
		const auto           text = hex.get<std::string>();
		std::vector<uint8_t> out;
		for (size_t i = 0; i < text.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(text.substr(i, 2), nullptr, 16)));
		return out;
	};
	const std::pair<const char*, int> plans[] = {{"dlaa", 2160}, {"ultra_quality", 1656}, {"quality", 1440}, {"balanced", 1296}, {"performance", 1080}, {"ultra_performance", 720}};
	for (const auto& [name, height]: plans) {
		std::ifstream file(std::string(KYTY_TITLE_PROFILES "/PPSA21564-render-") + name + ".json");
		const auto    plan  = nlohmann::json::parse(file, nullptr, false);
		auto          image = shipped;
		CHECK(!plan.is_discarded());
		for (const auto& write: plan["mods"][0]["memory"]) {
			const auto at = std::stoull(write["offset"].get<std::string>(), nullptr, 16);
			const auto on = bytes(write["on"]), off = bytes(write["off"]);
			if (at != kSelect + kSelectLoad && at != kHeights) continue; // (the other copies: not in this image)
			CHECK(std::equal(off.begin(), off.end(), image.begin() + static_cast<ptrdiff_t>(at)));
			std::copy(on.begin(), on.end(), image.begin() + static_cast<ptrdiff_t>(at));
		}
		const Code code = ReadCode(image.data(), image.size());
		CHECK(code.known && code.plan_h == height);
	}
	for (size_t i = 0; i < sizeof(kSelectBytes); i++) { // another version: any other byte
		auto other = shipped;
		other[kSelect + i] ^= 0x40;
		CHECK(!ReadCode(other.data(), other.size()).known);
	}
}
} // namespace

int main() {
	using namespace RenderResolution;
	TestFrameCheck();
	TestTierCodeWithPlans();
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
	const auto fixed_1440 = FixedHeights(1440);
	CHECK(fixed_1440.size() == 4 && fixed_1440.front() == 1440 && fixed_1440.back() == 720);
	const auto steps = ScaleSteps(100);
	CHECK(steps.front() == 100 && steps.back() == 50);
	CHECK(StepValue(steps, 75, 1) == 80);
	CHECK(StepValue(steps, 75, -1) == 67);
	CHECK(StepValue(steps, 100, 1) == 100);
	CHECK(StepValue(steps, 50, -1) == 50);
	CHECK(StepValue(steps, 70, 1) == 75); // a value between steps
	CHECK(StepValue(fixed_1440, 2160, -1) == 1440);
	CHECK(Snap(fixed_1440, 1500) == 1440);
	CHECK(Snap(fixed_1440, 500) == 720);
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

	// PPSA38500's scale: Scale of the game's start scale, Fixed at the output, inside [0.2, max].
	const double q = 2.0 / 3.0;
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 75}, q, q, 2160), 2160) == 1080);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 90}, q, q, 2160), 2160) == 1296);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 1296}, q, q, 2160), 2160) == 1296);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Fixed, 2160}, q, q, 2160), 2160) == 1440); // the memory plan's limit
	CHECK(HeightOf(ScaleFor(Choice {Kind::Game, 0}, q, q, 2160), 2160) == 1440);
	CHECK(HeightOf(ScaleFor(Choice {}, 0.5, q, 2160), 2160) == 1080);
	CHECK(ScaleFor(Choice {Kind::Fixed, 720}, q, q, 7200) >= 0.2);
	CHECK(MaxPercent(q, q) == 100);
	// G61: a Kyty upscaler's start (setter patched to the ultra_performance preset, 1/3): the rows refer to the PS5's 2/3
	const double up = 1.0 / 3.0, base = BaseScale(up, q, true);
	CHECK(base == q && BaseScale(up, q, false) == up && BaseScale(up, 0, true) == up);
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 50}, base, std::max(q, up), 2160), 2160) == 720);  // what runs
	CHECK(HeightOf(ScaleFor(Choice {Kind::Scale, 100}, base, std::max(q, up), 2160), 2160) == 1440); // the PS5's
	CHECK(HeightOf(ScaleFor(Choice {Kind::Game, 0}, base, std::max(q, up), 2160), 2160) == 1440);
	CHECK(MaxPercent(base, std::max(q, up)) == 100);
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

	// A step table (Wolverine 01.001.005): the settings block seen on the box, 9 6 9 6 0 3 3 5 3 (enable, count DRS off,
	// count sel 0 / 1, base sel 0 / 1, offset DRS off / sel 0 / sel 1). Step s renders row s + 2.
	const StepMode sel0 {0, 9, 5}, sel1 {3, 6, 3};
	CHECK(StepModeOk(sel0) && StepModeOk(sel1));
	CHECK(!StepModeOk(StepMode {3, 7, 0}) && !StepModeOk(StepMode {0, 0, 0}) && !StepModeOk(StepMode {-1, 3, 0}));
	CHECK(StepHeight(3) == 1440 && StepWidth(3) == 2560);
	CHECK(StepHeight(6) == 1080 && StepWidth(6) == 1920);
	CHECK(StepHeight(7) == 1008 && StepWidth(7) == 1792);
	CHECK(StepHeight(8) == 936 && StepWidth(8) == 1664);
	CHECK(StepHeight(0) == 1872 && StepHeight(9) == 0 && StepHeight(-1) == 0);
	CHECK((StepHeightsOf(sel1) == std::vector<int> {1440, 1296, 1152, 1080, 1008, 936}));
	CHECK(StepHeightsOf(sel0).size() == 9 && StepHeightsOf(sel0).front() == 1872 && StepHeightsOf(sel0).back() == 936);
	// The game's own formula on the box: level -3 held step 3 (2560x1440), level 0 step 6 (1920x1080).
	CHECK(StepOfLevel(sel1, -3) == 3);
	CHECK(StepOfLevel(sel1, 0) == 6);
	CHECK(StepOfLevel(sel1, -10) == 3 && StepOfLevel(sel1, 10) == 8); // clamped to the mode's range
	CHECK(StepLevel(sel1, 3) == -3 && StepLevel(sel1, 6) == 0 && StepLevel(sel1, 8) == 2);
	CHECK(StepLevel(sel0, 0) == -5 && StepLevel(sel0, 8) == 3);
	for (const StepMode& m: {sel0, sel1}) { // the level Kyty writes gives back the step it wants, in every step
		for (int st = m.base; st <= StepBottom(m); st++) CHECK(StepOfLevel(m, StepLevel(m, st)) == st);
	}
	// Fixed: the largest height not above the one chosen, in the mode; none that low: the mode's lowest step.
	CHECK(StepForHeight(sel1, 1440) == 3);
	CHECK(StepForHeight(sel1, 2160) == 3); // above the mode: its best
	CHECK(StepForHeight(sel1, 1872) == 3);
	CHECK(StepForHeight(sel1, 1080) == 6);
	CHECK(StepForHeight(sel1, 1100) == 6);
	CHECK(StepForHeight(sel1, 720) == 8); // below every step: the lowest
	CHECK(StepForHeight(sel0, 1872) == 0 && StepForHeight(sel0, 2160) == 0 && StepForHeight(sel0, 1800) == 1);
	CHECK(StepForHeight(StepMode {}, 1440) == -1);
	CHECK((StepFor(Choice {Kind::Fixed, 1080}, sel1) == 6));
	CHECK((StepFor(Choice {Kind::Fixed, 1296}, sel0) == 4));
	// Scale: the nearest step to N % of the mode's best height; above 100 is 100.
	CHECK(StepForScale(sel1, 100) == 3);
	CHECK(StepForScale(sel1, 150) == 3 && StepForScale(sel1, 115) == 3);
	CHECK(StepForScale(sel1, 75) == 6);  // 1080 of 1440
	CHECK(StepForScale(sel1, 90) == 4);  // 1296
	CHECK(StepForScale(sel1, 67) == 8);  // 964.8: 936 (28.8 away) is nearer than 1008 (43.2)
	CHECK(StepForScale(sel1, 50) == 8);  // 720: the lowest, 936
	CHECK(StepForScale(sel0, 100) == 0 && StepForScale(sel0, 50) == 8); // 1872 * 0.5 = 936
	CHECK(StepForScale(sel0, 75) == 3);  // 1404: 1440 (36 away) is nearer than 1296 (108)
	CHECK((StepFor(Choice {Kind::Scale, 80}, sel1) == 5)); // 1152 of 1440
	CHECK((StepFor(Choice {Kind::Game, 0}, sel1) == -1) && (StepFor(Choice {}, sel1) == -1));
	// The table's heights are valid Fixed values (the menu file keeps them); others still are not.
	for (int h: kStepHeights) CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));
	CHECK(Parse("fixed:1500").kind == Kind::Default);

	// A display-mode table (Demon's Souls 01.007.000): Scale of the Performance mode's 1440, multiples of 8; Fixed only
	// kFixedHeights; widths 16:9 to a multiple of 8.
	CHECK((ModeTableHeight(Choice {Kind::Scale, 100}, kModeTableHeight) == 1440));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 150}, kModeTableHeight) == 2160));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 115}, kModeTableHeight) == 1656));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 85}, kModeTableHeight) == 1224));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 67}, kModeTableHeight) == 968));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 60}, kModeTableHeight) == 864));
	CHECK((ModeTableHeight(Choice {Kind::Scale, 50}, kModeTableHeight) == 720));
	CHECK((ModeTableHeight(Choice {Kind::Fixed, 1800}, kModeTableHeight) == 1800));
	CHECK((ModeTableHeight(Choice {Kind::Fixed, 2016}, kModeTableHeight) == 0)); // a Wolverine step height: not here
	CHECK((ModeTableHeight(Choice {Kind::Game, 0}, kModeTableHeight) == 0) && (ModeTableHeight(Choice {}, kModeTableHeight) == 0));
	CHECK(ModeTableWidth(2160) == 3840 && ModeTableWidth(1800) == 3200 && ModeTableWidth(1656) == 2944);
	CHECK(ModeTableWidth(1440) == 2560 && ModeTableWidth(1224) == 2176 && ModeTableWidth(968) == 1720);
	CHECK(ModeTableWidth(864) == 1536 && ModeTableWidth(720) == 1280);
	// GT7: Scale of its 2160 (its 8K path above 2160 is the backend's to refuse); widths to a multiple of 16.
	CHECK((ModeTableHeight(Choice {Kind::Scale, 90}, 2160) == 1944) && Gt7Width(1944) == 3456);
	CHECK((ModeTableHeight(Choice {Kind::Scale, 67}, 2160) == 1448) && Gt7Width(1448) == 2576);
	CHECK((ModeTableHeight(Choice {Kind::Scale, 75}, 2160) == 1624) && Gt7Width(1624) == 2880); // (1620 to a multiple of 8)
	CHECK(Gt7Width(2160) == 3840 && Gt7Width(1440) == 2560 && Gt7Width(1656) == 2944 && Gt7Width(720) == 1280);
	for (int h: kFixedHeights) CHECK(Gt7Width(h) % 16 == 0 && h % 8 == 0);
	for (int s: kScaleSteps) {
		const int h = ModeTableHeight(Choice {Kind::Scale, s}, kModeTableHeight);
		CHECK(h % 8 == 0 && ModeTableWidth(h) % 8 == 0 && h >= 720 && h <= 2160);
	}

	// Astro Bot 01.019.000's tiers: its own three live; the heights between them resize tier 3 at start.
	CHECK(TierNow(2160, 0) == 4 && TierNow(1872, 0) == 3 && TierNow(1368, 0) == 2);
	CHECK(TierNow(1800, 0) == -1 && TierNow(1440, 0) == -1 && TierNow(4000, 0) == -1);
	CHECK(TierNow(1440, 1440) == 3 && TierNow(1872, 1440) == -1 && TierNow(1800, 1440) == -1 && TierNow(2160, 1440) == 4 &&
	      TierNow(1368, 1440) == 2);
	CHECK(TierWidth(4) == 3840 && TierHeight(3) == 1872 && TierWidth(2) == 2432 && TierHeight(5) == 0 && TierWidth(-1) == 0);
	CHECK(TierWidth(3, 1656) == 2944 && TierHeight(3, 1656) == 1656 && TierWidth(4, 1656) == 3840 && TierHeight(2, 1656) == 1368);
	CHECK(TierPatchFor(Choice {Kind::Fixed, 1440}) == 1440 && TierPatchFor(Choice {Kind::Fixed, 1872}) == 0 &&
	      TierPatchFor(Choice {Kind::Fixed, 2160}) == 0 && TierPatchFor(Choice {Kind::Scale, 80}) == 0 &&
	      TierPatchFor(Choice {Kind::Game, 0}) == 0);
	for (int h: kTierOffered) {
		CHECK(Parse(Key(Choice {Kind::Fixed, h}).c_str()) == (Choice {Kind::Fixed, h}));
		// Every offered height is held in a run started with it: a tier of its own, or tier 3 resized.
		CHECK(TierHeight(TierNow(h, TierPatchFor(Choice {Kind::Fixed, h})), TierPatchFor(Choice {Kind::Fixed, h})) == h);
	}
	for (int h: kTierPatchHeights) { // 16:9, whole half and quarter sizes like the game's own rows (W % 128, H % 72)
		CHECK(h * 16 % 9 == 0 && TierWidth(3, h) % 128 == 0 && h % 72 == 0 && h < 2160);
	}

	// Saros 01.005.002's dynamic-resolution bounds (percent of the 2160 output; the game's 41.666 .. 60).
	{
		using Loader::RenderDrsBounds::BoundsFor;
		const auto near = [](double a, double b) { return std::fabs(a - b) < 1e-3; };
		const auto f1440 = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false);
		CHECK(near(f1440.max, 66.667) && near(f1440.min, 41.666));
		const auto f720 = BoundsFor(static_cast<int>(Kind::Fixed), 720, false);
		CHECK(near(f720.max, 33.333) && near(f720.min, 33.333)); // min never above max
		const auto f2160 = BoundsFor(static_cast<int>(Kind::Fixed), 2160, true);
		CHECK(near(f2160.max, 100) && near(f2160.min, 100)); // the lock
		const auto s150 = BoundsFor(static_cast<int>(Kind::Scale), 150, false);
		CHECK(near(s150.max, 90) && near(s150.min, 41.666)); // Scale moves the upper bound only
		const auto s100 = BoundsFor(static_cast<int>(Kind::Scale), 100, false);
		CHECK(near(s100.max, 60) && near(s100.min, 41.666)); // the game's own
		const auto s50 = BoundsFor(static_cast<int>(Kind::Scale), 50, false);
		CHECK(near(s50.max, 30) && near(s50.min, 30)); // the game's floor capped at the upper bound: one size
		const auto s50f = BoundsFor(static_cast<int>(Kind::Scale), 50, false, 450);
		CHECK(near(s50f.max, 30) && near(s50f.min, 20.833)); // 450p .. 648p: what Scale 50 % was before the floor row
		const auto f1440f = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false, 1080);
		CHECK(near(f1440f.max, 66.667) && near(f1440f.min, 50)); // a floor above the game's
		const auto f720f = BoundsFor(static_cast<int>(Kind::Fixed), 720, false, 1080);
		CHECK(near(f720f.max, 33.333) && near(f720f.min, 33.333)); // a floor above the upper bound: capped
		const auto gf = BoundsFor(static_cast<int>(Kind::Game), 0, false, 720);
		CHECK(near(gf.max, 60) && near(gf.min, 33.333)); // Game's upper bound with a floor
		// Another title's own bounds (PPSA10112: 60 .. 100): Scale is of its maximum, the game's floor its minimum.
		const auto t67 = BoundsFor(static_cast<int>(Kind::Scale), 67, false, 0, 60.0, 100.0);
		CHECK(near(t67.max, 67) && near(t67.min, 60));
		const auto t50 = BoundsFor(static_cast<int>(Kind::Scale), 50, false, 0, 60.0, 100.0);
		CHECK(near(t50.max, 50) && near(t50.min, 50)); // the game's floor capped at the upper bound
		const auto t150 = BoundsFor(static_cast<int>(Kind::Scale), 150, false, 0, 60.0, 100.0);
		CHECK(near(t150.max, 100) && near(t150.min, 60)); // never above the output
		const auto t1440 = BoundsFor(static_cast<int>(Kind::Fixed), 1440, false, 1080, 60.0, 100.0);
		CHECK(near(t1440.max, 66.667) && near(t1440.min, 50));
		const auto tg = BoundsFor(static_cast<int>(Kind::Game), 0, false, 0, 60.0, 100.0);
		CHECK(tg.max == 0 && tg.min == 0); // Game without a floor: none, the game's own
		// The TAA step writing at 1440p (the Upscale to row): the same render heights as percentages of 1440p.
		using Loader::RenderDrsBounds::BoundsAtOutput;
		const auto o67 = BoundsAtOutput(t67, 60.0, 100.0, 1440); // 1296p .. 1447p -> 90 % .. 100 % (never above the target)
		CHECK(near(o67.max, 100) && near(o67.min, 90));
		const auto o50 = BoundsAtOutput(t50, 60.0, 100.0, 1440); // 1080p -> 75 %
		CHECK(near(o50.max, 75) && near(o50.min, 75));
		const auto og = BoundsAtOutput(tg, 60.0, 100.0, 1440); // Game: the game's 1296p .. 2160p -> 90 % .. 100 %
		CHECK(near(og.max, 100) && near(og.min, 90));
		const auto o18 = BoundsAtOutput(BoundsFor(static_cast<int>(Kind::Fixed), 1080, false, 720, 60.0, 100.0), 60.0, 100.0, 1800);
		CHECK(near(o18.max, 60) && near(o18.min, 40)); // 720p .. 1080p of 1800p
		const auto o4k = BoundsAtOutput(t67, 60.0, 100.0, 2160);
		CHECK(near(o4k.max, 67) && near(o4k.min, 60)); // the 2160p output: unchanged
		const auto df = BoundsFor(static_cast<int>(Kind::Default), 0, true, 720);
		CHECK(near(df.max, 60) && near(df.min, 60)); // (the lock)
		const auto g = BoundsFor(static_cast<int>(Kind::Game), 0, false);
		CHECK(g.max == 0 && g.min == 0);
	}

	// A title with bounds for each graphics mode (PPSA13195: Balanced 50 .. 66.67, Performance 90 .. 100), ours 44 .. 50.
	{
		using Loader::RenderDrsBounds::ForeignMode;
		const float ours[2][2] = {{44, 44}, {50, 50}}, other[2][2] = {{90, 90}, {100, 100}}, own[2][2] = {{50, 50}, {66.67f, 66.67f}};
		const float half[2][2] = {{90, 44}, {50, 50}}, first[2][2] = {{90, 90}, {50, 50}};
		CHECK(!ForeignMode(ours, 44, 50, 50.0, 66.67));
		CHECK(ForeignMode(other, 44, 50, 50.0, 66.67));
		CHECK(!ForeignMode(own, 44, 50, 50.0, 66.67)); // the known mode again: ours are put back
		CHECK(!ForeignMode(half, 44, 50, 50.0, 66.67) && !ForeignMode(first, 44, 50, 50.0, 66.67)); // not all written yet
		using Loader::RenderDrsBounds::KeepsFsr2Off;
		CHECK(KeepsFsr2Off("fsr3", "p.json") && KeepsFsr2Off("hlx_fsr4", "p.json"));
		CHECK(!KeepsFsr2Off("game", "p.json") && !KeepsFsr2Off("", "p.json") && !KeepsFsr2Off(nullptr, "p.json"));
		CHECK(!KeepsFsr2Off("fsr3", nullptr) && !KeepsFsr2Off("fsr3", ""));
	}

	// The help texts of these titles hold their own numbers and no other's (G156: PPSA10112 read of 900p, 1296p and TSR).
	{
		const auto heights = [](const std::string& text) { // every "<number>p" and version number in it
			std::vector<int> out;
			for (size_t i = 0; i < text.size(); i++) {
				if (std::isdigit(static_cast<unsigned char>(text[i])) == 0) continue;
				size_t end = i;
				while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])) != 0) end++;
				out.push_back(std::atoi(text.substr(i, end - i).c_str()));
				i = end;
			}
			return out;
		};
		CHECK((heights(BoundsNote(1296, 2160, 2160)) == std::vector<int> {1296, 2160, 5}));
		CHECK((heights(BoundsNote(900, 1296, 2160)) == std::vector<int> {900, 1296, 5, 1296}));
		CHECK((heights(LowestNote(1296)) == std::vector<int> {1296, 5}));
		CHECK(BoundsNote(1296, 2160, 2160).find("larger render buffers") == std::string::npos); // (there is nothing above its own)
		CHECK(BoundsNote(900, 1296, 2160).find("Above 1296p") != std::string::npos && BoundsNote(900, 1296, 2160).find("TSR") == std::string::npos);
	}

	// The floor in the menu file's value (",min:<H>").
	{
		CHECK((Parse("scale:75,min:540") == Choice {Kind::Scale, 75, 540}));
		CHECK((Parse("fixed:1440,min:1080") == Choice {Kind::Fixed, 1440, 1080}));
		CHECK((Parse("game,min:720") == Choice {Kind::Game, 0, 720}));
		CHECK((Parse("scale:75,min:541") == Choice {Kind::Scale, 75, 0})); // not an offered floor: none
		CHECK((Parse("scale:75,min:") == Choice {Kind::Scale, 75, 0}));
		CHECK(Parse("scale:74,min:720").kind == Kind::Default);
		CHECK(Parse(",min:720").kind == Kind::Default);
		CHECK(Parse(",min:720").floor == 0);
		CHECK(Key(Choice {Kind::Scale, 75, 540}) == "scale:75,min:540");
		CHECK(Key(Choice {Kind::Game, 0, 720}) == "game,min:720");
		CHECK(Key(Choice {Kind::Default, 0, 720}) == "game,min:720");
		CHECK((Choice {Kind::Scale, 75, 540} != Choice {Kind::Scale, 75, 0}));
		for (const char* v: {"game", "scale:50", "fixed:1080", "game,min:450", "scale:150,min:1296", "fixed:720,min:648"}) {
			CHECK(Key(Parse(v)) == v);
		}
	}

	if (g_failed != 0) {
		std::fprintf(stderr, "RenderResolutionTests: %d failed\n", g_failed);
		return 1;
	}
	std::printf("RenderResolutionTests: all passed\n");
	return 0;
}
