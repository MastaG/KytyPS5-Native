#ifndef KYTY_LOADER_RENDER_RESOLUTION_H_
#define KYTY_LOADER_RENDER_RESOLUTION_H_

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

// The Home menu's "Render resolution" rows (Game / Fixed, and Scale for a game with limits to set) and the Decky plugin's: one choice per
// game, kept in the game's menu file as KYTY_RENDER_RESOLUTION (the run script passes it on; the env file's line wins):
//   game        what the game does on a PS5 (its own render size, or its own dynamic resolution)
//   fixed:<H>   a render height of H lines at the current output, in every mode: a height of one table (kFixedHeights)
//   scale:<N>   N percent (kScaleSteps) of the game's own upper limit, for a title whose engine moves its size between limits
//               (loader/renderDrsBounds.h). Every other title had it too, until 2026-12-31: such a line comes to the nearest height of the
//               table there (AsHeight), and stays in the file until the player chooses a height
//   no line     the title default (Default): as before this choice existed
// A percentage of anything is only a label (ShareLabel). An upscaler and a game's own half-size passes work with whole 128x72 blocks of
// a 4K picture; at 1715x964 (67 % of 1440 lines, cut to whole pixels) PPSA38500 drew red over a blue door.
// A game with dynamic resolution (DRS) takes the value as an upper limit: its mode can allow less.
// A DRS title whose backend sets the lower limit too (PPSA07631: loader/renderDrsBounds.h) takes ",min:<H>" after any of
// them ("game,min:720", "scale:75,min:576"): the lowest render height, one of kFloorHeights; without it the game's own.
// Other backends ignore it.
// Backends: PPSA38500's live render scale (01.002.001, 01.003.001) (runtimeLinker.cpp, loader/liveRenderScale.h) and the
// resolution table of a title whose profile maps it (picture/titles/resolutionTable.h). Pure logic here, shared by the menu, the backends and the unit test.
namespace RenderResolution {

enum class Kind : int { Default = 0, Game = 1, Scale = 2, Fixed = 3 };

struct Choice {
	Kind kind  = Kind::Default;
	int  value = 0; // Scale: percent of the upper limit; Fixed: height in lines
	int  floor = 0; // DRS lower limit, a height in kFloorHeights; 0: the game's own

	bool operator==(const Choice& o) const { return kind == o.kind && value == o.value && floor == o.floor; }
	bool operator!=(const Choice& o) const { return !(*this == o); }
};

// Percent of a title's own upper limit, largest first. (Above 100 only up to the output.)
constexpr int kScaleSteps[] = {150, 115, 100, 90, 85, 80, 75, 67, 60, 50};
// The table of render heights, largest first: 16:9 in whole pixels, each a whole number of kSizeStep.
constexpr int kSizeStep       = 72; // lines, 128 pixels wide
constexpr int kFixedHeights[] = {2160, 1800, 1656, 1440, 1296, 1152, 1080, 1008, 936, 864, 720};
// The outputs below 4K that an upscaler of Kyty's can fill (the player's Upscale to, KYTY_UPSCALE_OUTPUT), largest first. The options of that row
// (beta/image-options.json) are the same: image_pipeline_tests.
constexpr int kReducedOutputs[] = {1800, 1440, 1080};
// `lines` where it is one of them, else 0.
constexpr int ReducedOutput(int lines) {
	for (const int h: kReducedOutputs) {
		if (h == lines) return h;
	}
	return 0;
}
// Lower limits a DRS title's floor row offers, largest first, beside the game's own (PPSA07631: 900 lines). The former ones that were no
// whole number of steps are still taken from a menu file, as the nearest one here.
constexpr int kFloorHeights[]  = {1296, 1152, 1080, 936, 864, 720, 648, 576, 504, 432};
constexpr int kFormerFloors[] = {900, 810, 540, 450};
// Wolverine 01.001.005's resolution table (RVA 0x9b7e7d0, 20-byte rows: u32 width, u32 height, three floats), largest
// first; its DRS step s renders row s + kStepRow. Fixed heights there are these rows' (a step table, below).
constexpr int kStepWidths[]  = {3840, 3584, 3328, 3072, 2816, 2560, 2304, 2048, 1920, 1792, 1664};
constexpr int kStepHeights[] = {2160, 2016, 1872, 1728, 1584, 1440, 1296, 1152, 1080, 1008, 936};
constexpr int kStepRow       = 2;
// Astro Bot 01.019.000's render tiers that its own Fixed Resolution setting holds (loader/renderFixedTier.h), largest
// first: tiers 4, 3, 2 (tiers 1 and 0 post-process at 2432x1368 and are not offered). 1368 is the PS5's gameplay cap.
constexpr int kTierHeights[] = {2160, 1872, 1368};
// The heights between them: tier 3 resized at start (W = H * 16 / 9, all of kFixedHeights below 2160), then held.
constexpr int kTierPatchHeights[] = {1800, 1656, 1440, 1296, 1080, 720};
// Astro Bot's Fixed heights, largest first: its tiers and the resized tier 3's.
constexpr int kTierOffered[] = {2160, 1872, 1800, 1656, 1440, 1368, 1296, 1080, 720};

inline bool InList(const int* list, size_t n, int v) {
	for (size_t i = 0; i < n; i++) {
		if (list[i] == v) return true;
	}
	return false;
}

// The height of `list` (largest first) nearest to `lines`, and of two as near the larger one; none of them above `most`: the smallest.
inline int Nearest(const int* list, size_t n, double lines, int most = 2160) {
	int best = 0;
	for (size_t i = 0; i < n; i++) {
		if (list[i] <= most && (best == 0 || std::fabs(list[i] - lines) < std::fabs(best - lines))) best = list[i];
	}
	return best != 0 ? best : list[n - 1];
}
// ... of the table.
inline int NearestHeight(double lines, int most = 2160) {
	return Nearest(kFixedHeights, std::size(kFixedHeights), lines, most);
}
// The height that a Scale line of a title without limits means: `base`, the size it was a percentage of. A game with two modes, each
// with a size of its own, keeps both at 100 %, as it always did.
inline Choice AsHeight(Choice c, double base, int most = 2160, bool two_modes = false) {
	if (c.kind != Kind::Scale) return c;
	if (two_modes && c.value == 100) return {Kind::Game, 0, c.floor};
	return {Kind::Fixed, NearestHeight(base * c.value / 100.0, most), c.floor};
}

// ",min:<H>" at the end of a value: H when it is one of kFloorHeights, the nearest of them for a former one, else 0. `len` gets the length before it.
inline int ParseFloor(const char* v, size_t* len) {
	const char* m = v != nullptr ? std::strstr(v, ",min:") : nullptr;
	if (len != nullptr) *len = v == nullptr ? 0 : m != nullptr ? static_cast<size_t>(m - v) : std::strlen(v);
	if (m == nullptr) return 0;
	char*      end = nullptr;
	const long h   = std::strtol(m + 5, &end, 10);
	if (end == m + 5 || *end != '\0') return 0;
	const int lines = static_cast<int>(h);
	if (InList(kFormerFloors, std::size(kFormerFloors), lines)) return Nearest(kFloorHeights, std::size(kFloorHeights), lines);
	return InList(kFloorHeights, std::size(kFloorHeights), lines) ? lines : 0;
}

// "game", "scale:<N>" with N in kScaleSteps, "fixed:<H>" with H in kFixedHeights, kStepHeights or kTierHeights, each
// with an optional ",min:<H>" (ParseFloor); anything else is Default.
inline Choice ParseBase(const char* v);
inline Choice Parse(const char* v) {
	size_t      len   = 0;
	const int   floor = ParseFloor(v, &len);
	if (v == nullptr) return {};
	const std::string base(v, len);
	Choice            c = ParseBase(base.c_str());
	if (c.kind != Kind::Default) c.floor = floor;
	return c;
}
inline Choice ParseBase(const char* v) {
	Choice c;
	if (v == nullptr) return c;
	if (std::strcmp(v, "game") == 0) {
		c.kind = Kind::Game;
		return c;
	}
	const bool scale = std::strncmp(v, "scale:", 6) == 0;
	const bool fixed = std::strncmp(v, "fixed:", 6) == 0;
	if (!scale && !fixed) return c;
	char*      end = nullptr;
	const long n   = std::strtol(v + 6, &end, 10);
	if (end == v + 6 || *end != '\0') return c;
	if (scale && InList(kScaleSteps, std::size(kScaleSteps), static_cast<int>(n))) {
		c.kind  = Kind::Scale;
		c.value = static_cast<int>(n);
	} else if (fixed && (InList(kFixedHeights, std::size(kFixedHeights), static_cast<int>(n)) ||
	                     InList(kStepHeights, std::size(kStepHeights), static_cast<int>(n)) ||
	                     InList(kTierHeights, std::size(kTierHeights), static_cast<int>(n)))) {
		c.kind  = Kind::Fixed;
		c.value = static_cast<int>(n);
	}
	return c;
}

// The menu file's value ("" for Default: no line; with a floor, Default is written as "game").
inline std::string Key(const Choice& c) {
	std::string k;
	switch (c.kind) {
		case Kind::Game: k = "game"; break;
		case Kind::Scale: k = "scale:" + std::to_string(c.value); break;
		case Kind::Fixed: k = "fixed:" + std::to_string(c.value); break;
		default: k = c.floor > 0 ? "game" : ""; break;
	}
	if (c.floor > 0) k += ",min:" + std::to_string(c.floor);
	return k;
}

inline const char* KindName(Kind k) {
	return k == Kind::Scale ? "Scale" : k == Kind::Fixed ? "Fixed" : "Game";
}

// Left / Right on the first row: Game -> Scale -> Fixed -> Game (Default steps as from Game); without Scale where a title has none.
inline Kind StepKind(Kind k, int step, bool scale) {
	if (!scale) return k == Kind::Fixed || k == Kind::Scale ? Kind::Game : Kind::Fixed;
	const int at = k == Kind::Scale ? 1 : k == Kind::Fixed ? 2 : 0;
	const int to = (at + (step < 0 ? 2 : 1)) % 3;
	return to == 1 ? Kind::Scale : to == 2 ? Kind::Fixed : Kind::Game;
}

// The steps of a list (largest first) that are at most `max`.
inline std::vector<int> Upto(const int* list, size_t n, int max) {
	std::vector<int> out;
	for (size_t i = 0; i < n; i++) {
		if (list[i] <= max) out.push_back(list[i]);
	}
	return out;
}
inline std::vector<int> ScaleSteps(int max_percent) {
	return Upto(kScaleSteps, std::size(kScaleSteps), max_percent);
}
inline std::vector<int> FixedHeights(int max_height) {
	return Upto(kFixedHeights, std::size(kFixedHeights), max_height);
}

// The step of `list` (largest first) at `value`, or the largest one not above it, or the smallest.
inline int Snap(const std::vector<int>& list, int value) {
	for (int v: list) {
		if (v <= value) return v;
	}
	return list.empty() ? value : list.back();
}

// Right (step > 0): the next larger value; Left: the next smaller one. No wrap: a step is one change of the game's
// render size (a reset in PPSA38500). A value not in the list steps from where it would be.
inline int StepValue(const std::vector<int>& list, int value, int step) {
	if (list.empty()) return value;
	if (step > 0) {
		int up = value;
		for (int v: list) {
			if (v > value) up = v; // (largest first: the last one above is the next larger)
		}
		return up;
	}
	for (int v: list) {
		if (v < value) return v;
	}
	return value;
}

// ---- A table of render levels (Ghost of Yotei: 128x72 steps down from 3840x2160, 0..24) ----
constexpr int kLevelLowest = 24;
inline int LevelHeight(int level) {
	return 2160 - 72 * level;
}
// The level whose height is the nearest not above `h` (the asked size is a limit, never exceeded).
inline int LevelForHeight(int h) {
	if (h >= 2160) return 0;
	const int l = (2160 - h + 71) / 72;
	return l > kLevelLowest ? kLevelLowest : l;
}
// The level for a choice on a table whose current mode's best level is `best` (-1 unknown: 0), at an upscaler target
// whose top level is `top` (0 at 4K): Fixed is a height, a former Scale line the table's height nearest to that percent of the mode's
// best size. Never above the mode's best (the game clamps to it anyway) nor the target. -1 for Game and Default (no override from this choice).
inline int LevelFor(const Choice& c, int best, int top) {
	const int b = best < 0 ? 0 : best;
	int       l = -1;
	if (c.kind == Kind::Fixed) {
		l = LevelForHeight(c.value);
	} else if (c.kind == Kind::Scale) {
		l = c.value >= 100 ? b : LevelForHeight(NearestHeight(LevelHeight(b) * c.value / 100.0));
	} else {
		return -1;
	}
	if (l < b) l = b;
	if (l < top) l = top;
	return l;
}

// ---- A step table with a range per graphics mode (Wolverine 01.001.005: loader/renderStepTable.cpp) ----
// The game's DRS controller moves its step between base and base + count - 1 of the current mode (its settings block's
// sel); step s renders kStepHeights[s + kStepRow]. With its fixed-path flag set it holds
// step = base + clamp(level + offset, 0, count - 1) instead (StepOfLevel), which is what the backend writes.
struct StepMode {
	int base = 0, count = 0, offset = 0;
};
constexpr int kStepCount = static_cast<int>(std::size(kStepHeights)) - kStepRow; // steps 0..8
inline bool StepModeOk(const StepMode& m) {
	return m.count >= 1 && m.base >= 0 && m.base + m.count <= kStepCount;
}
inline int StepHeight(int step) {
	return step >= 0 && step < kStepCount ? kStepHeights[step + kStepRow] : 0;
}
inline int StepWidth(int step) {
	return step >= 0 && step < kStepCount ? kStepWidths[step + kStepRow] : 0;
}
inline int StepBottom(const StepMode& m) {
	return m.base + m.count - 1;
}
// The mode's heights, largest first (its best step, base, first).
inline std::vector<int> StepHeightsOf(const StepMode& m) {
	std::vector<int> out;
	for (int s = m.base; StepModeOk(m) && s <= StepBottom(m); s++) out.push_back(StepHeight(s));
	return out;
}
// Fixed: the mode's step with the largest height not above `h`; none that low: the mode's lowest step.
inline int StepForHeight(const StepMode& m, int h) {
	if (!StepModeOk(m)) return -1;
	for (int s = m.base; s <= StepBottom(m); s++) {
		if (StepHeight(s) <= h) return s;
	}
	return StepBottom(m);
}
// A former Scale line: the mode's step nearest to `percent` (above 100 counts as 100) of its best height; a tie takes the larger.
inline int StepForScale(const StepMode& m, int percent) {
	if (!StepModeOk(m)) return -1;
	const double want = StepHeight(m.base) * (percent > 100 ? 100 : percent) / 100.0;
	int          best = m.base;
	for (int s = m.base; s <= StepBottom(m); s++) {
		if (std::fabs(StepHeight(s) - want) < std::fabs(StepHeight(best) - want)) best = s;
	}
	return best;
}
// The step a choice holds in a mode; -1 for Game and Default (the game's own DRS) or a mode not understood.
inline int StepFor(const Choice& c, const StepMode& m) {
	if (c.kind == Kind::Fixed) return StepForHeight(m, c.value);
	if (c.kind == Kind::Scale) return StepForScale(m, c.value);
	return -1;
}
// The fixed path's level that holds `step` (inside the mode), and the step the game takes from a level.
inline int StepLevel(const StepMode& m, int step) {
	return step - m.base - m.offset;
}
inline int StepOfLevel(const StepMode& m, int level) {
	int i = level + m.offset;
	if (i < 0) i = 0;
	if (i > m.count - 1) i = m.count - 1;
	return m.base + i;
}

// ---- A continuous scale (PPSA38500: render size = output * scale, scale in [0.2, 1]) ----
// The scale the rows' percentages and Game refer to: the game's own. A start with a Kyty upscaler has the setter patched
// to its render preset's scale (gamePatch.cpp, KYTY_RENDER_PRESET_PATCH), which the run script already picked from this
// row (gaps.md G39); taking that as the base applied the percent twice (Scale 50 % running 720p was labelled
// "100 % · 720p", 50 % came to 432p: gaps.md G61). With the patch the base is the PS5's shipped scale.
inline double BaseScale(double setter_scale, double ps5_scale, bool preset_patched) {
	return preset_patched && ps5_scale > 0 ? ps5_scale : setter_scale;
}
// The scale for a choice: Fixed a height at `output_h`; Game and Default the game's start scale. Kept inside [0.2, max_scale].
inline double ScaleFor(const Choice& c, double game_scale, double max_scale, int output_h) {
	double s = game_scale;
	if (c.kind == Kind::Fixed && output_h > 0) s = static_cast<double>(c.value) / output_h;
	if (s > max_scale) s = max_scale;
	if (s < 0.2) s = 0.2;
	return s;
}
inline int HeightOf(double scale, int output_h) {
	return static_cast<int>(std::lround(scale * output_h));
}
// ---- Labels ----
// "4K", "1440p": as the menu names an output.
inline std::string OutputName(int lines) {
	return lines == 2160 ? "4K" : std::to_string(lines) + "p";
}
// What a render height is to the picture made of it: its share of the upscaler's output ("60 % of 1800p"), or that the game only stretches
// it ("stretched to 4K"). "": nothing to say.
inline std::string ShareLabel(int render_h, int output_h, bool stretched) {
	if (render_h <= 0 || output_h <= 0) return "";
	if (stretched) return render_h < output_h ? "stretched to " + OutputName(output_h) : "";
	return std::to_string(static_cast<int>(std::lround(100.0 * render_h / output_h))) + " % of " + OutputName(output_h);
}

// The second row's value: always the resulting height. "1440p (PS5) · 67 % of 4K"; "up to " for a DRS title; " (PS5)" when it is the game's
// own size; `share`: ShareLabel's. A Scale has its own percent: "75 % · up to 936p".
inline std::string ValueLabel(const Choice& c, int height, bool drs, int ps5_h, const std::string& share) {
	std::string s;
	if (c.kind == Kind::Scale) s = std::to_string(c.value) + " % \xc2\xb7 ";
	if (drs) s += "up to ";
	s += std::to_string(height) + "p";
	if (ps5_h > 0 && height == ps5_h) s += " (PS5)";
	if (c.kind != Kind::Scale && !share.empty()) s += " \xc2\xb7 " + share;
	return s;
}

// ---- Astro Bot 01.019.000's render tiers (0 1920x1080, 1 and 2 2432x1368, 3 3328x1872, 4 3840x2160) ----
// `patched_h`: the height tier 3 was resized to at this start (0: its own 1872).
inline int TierHeight(int tier, int patched_h = 0) {
	constexpr int h[] = {1080, 1368, 1368, 1872, 2160};
	if (tier == 3 && patched_h > 0) return patched_h;
	return tier >= 0 && tier < 5 ? h[tier] : 0;
}
inline int TierWidth(int tier, int patched_h = 0) {
	constexpr int w[] = {1920, 2432, 2432, 3328, 3840};
	if (tier == 3 && patched_h > 0) return patched_h * 16 / 9;
	return tier >= 0 && tier < 5 ? w[tier] : 0;
}
// The height tier 3 is resized to at start for a choice (0: none; a tier's own height or not Fixed).
inline int TierPatchFor(const Choice& c) {
	return c.kind == Kind::Fixed && InList(kTierPatchHeights, std::size(kTierPatchHeights), c.value) ? c.value : 0;
}
// The tier that holds a Fixed height in this run, tier 3 resized to `patched_h` at start (0: not resized); -1: none in
// this run (a height between the tiers other than the one tier 3 has: from the next start).
inline int TierNow(int height, int patched_h) {
	if (height == 2160) return 4;
	if (height == 1368) return 2;
	return height == (patched_h > 0 ? patched_h : 1872) ? 3 : -1;
}

// ---- A render size written at start (loader/renderModeTable.h): Demon's Souls 01.007.000's display-mode table, Gran
// Turismo 7 01.710.000's render-size immediates; no dynamic resolution. Fixed is one of kFixedHeights.
constexpr int kModeTableHeight = 1440; // the Performance mode's render height (2560x1440 -> 3840x2160 on a PS5)

// 16:9 width for a height, a multiple of 8 (1440 -> 2560, 968 -> 1720).
inline int ModeTableWidth(int h) {
	return h * 16 / 9 / 8 * 8;
}
// GT7: 16:9 width for a height, to the nearest multiple of 16 (its checkerboard halves it; 1448 -> 2576).
inline int Gt7Width(int h) {
	return static_cast<int>(std::lround(h * 16.0 / 9.0 / 16.0)) * 16;
}
// The render height a choice writes (0: none, the game's own sizes). `game`: what it is without a choice, where that is known.
inline int ModeTableHeight(const Choice& c, int game = 0) {
	if (c.kind == Kind::Game || c.kind == Kind::Default) return game;
	return c.kind == Kind::Fixed && InList(kFixedHeights, std::size(kFixedHeights), c.value) ? c.value : 0;
}

// The height of the start preset that stands for `lines`: the largest not above it, or the smallest (kytyps5-run.sh, rr_preset). `presets`: with a height each.
template <class Presets>
int PresetLinesFor(const Presets& presets, int lines) {
	int below = 0, smallest = 0;
	for (const auto& p: presets) {
		if (p.height <= lines) below = std::max(below, p.height);
		smallest = smallest == 0 ? p.height : std::min(smallest, p.height);
	}
	return below != 0 ? below : smallest;
}

// The status line under the rows, from what Kyty knows (0 / empty: unknown, left out):
// "Game mode: <mode> · PS5 renders <h>p (dynamic <lo>-<hi>) · now <h>p".
inline std::string StatusLine(const std::string& mode, int ps5_h, bool ps5_upto, int dyn_lo, int dyn_hi, int now_h) {
	std::vector<std::string> parts;
	if (!mode.empty()) parts.push_back("Game mode: " + mode);
	if (ps5_h > 0 || (dyn_lo > 0 && dyn_hi > 0)) {
		std::string p = "PS5: ";
		if (ps5_h > 0) p += (ps5_upto ? "up to " : "") + std::to_string(ps5_h) + "p";
		if (dyn_lo > 0 && dyn_hi > 0 && dyn_lo != dyn_hi) {
			p += (ps5_h > 0 ? " (" : "") + std::to_string(dyn_lo) + "-" + std::to_string(dyn_hi) + (ps5_h > 0 ? ")" : "p");
		} else if (ps5_h <= 0 && dyn_hi > 0) {
			p += std::to_string(dyn_hi) + "p";
		}
		parts.push_back(p);
	}
	if (now_h > 0) parts.push_back("now " + std::to_string(now_h) + "p");
	std::string out;
	for (const auto& p: parts) {
		out += (out.empty() ? "" : " \xc2\xb7 ") + p;
	}
	return out;
}

} // namespace RenderResolution

#endif /* KYTY_LOADER_RENDER_RESOLUTION_H_ */
