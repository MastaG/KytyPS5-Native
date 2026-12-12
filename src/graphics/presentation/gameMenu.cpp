#include "graphics/presentation/gameMenu.h"

#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/exitVideo.h"
#include "loader/gamePatch.h"
#include "loader/graphicsSettings.h"
#include "loader/liveRenderScale.h"
#include "loader/renderResolution.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderFixedTier.h"
#include "loader/renderModeTable.h"
#include "loader/renderStepTable.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/videoOut.h"
#include "common/emulatorConfig.h"
#include "libs/controller.h"
#include "libs/padProfiles.h"
#include "libs/steamGripHaptics.h"
#include "imgui.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::Graphics {

namespace {

enum class Page : uint8_t { Closed, Main, Cheats, Upscaling, Picture, Controllers, Pad, PadMapping, ConfirmExit, ConfirmRestart };

enum MainItem : int {
	ItemResume,
	ItemMonitoring,
	ItemUpscaling, // "Graphics": the Upscaling page (upscaling rows, Post-processing, the title's graphics settings)
	ItemCheats,
	ItemControllers,
	ItemRestart, // only when the launch wrapper offers a restart (RestartExitCode()); skipped otherwise
	ItemExit,
	MainItemCount
};
// Graphics settings on the Upscaling page (loader/graphicsSettings.h): one row per setting, then these.
enum GraphicsAction : int { GfxApply, GfxSave, GfxRestore, GfxActionCount };
// Controllers page: one row per pad, the keyboard, Back.
constexpr int kPadRowsMax = 8;
struct PadRows {
	std::array<Libs::Controller::PadEntry, kPadRowsMax> pads {};
	int                                                n = 0;
	[[nodiscard]] int Keyboard() const { return n; }
	[[nodiscard]] int Back() const { return n + 1; }
	[[nodiscard]] int Count() const { return n + 2; }
};
PadRows ReadPadRows() {
	PadRows rows;
	rows.n = Libs::Controller::PadList(rows.pads.data(), kPadRowsMax);
	return rows;
}
// Render resolution (Game / Scale / Fixed and its value): a title with a backend for it (GTA VI's live render scale,
// Ghost of Yotei's mapped table), live where the backend can, kept in the menu file. Render resolution as a preset and
// output resolution: choices for the next start (the title sizes its frame for them at boot), written to the menu
// file; shown when the title offers more than its own size (UpscalingItems).
enum UpscalingItem : int { UpItemUpscaler, UpItemSharpness, UpItemFrameGen, UpItemFlipRate, UpItemRenderMode, UpItemRenderValue, UpItemRender, UpItemOutput, UpItemHlxBackend, UpItemBack };
// The Exit and Restart confirm pages: the action, Cancel.
enum ConfirmItem : int { ConfirmExitGame, ConfirmCancel, ConfirmItemCount };
// Picture page (post-processing, presentation/postFx.h), a submenu of the Upscaling page under this name: the values in
// PostFx::Value's order, then Reset and Back.
constexpr const char* kPictureName = "Post-processing";
enum PictureItem : int { PicSharpen, PicDeband, PicSaturation, PicVibrance, PicContrast, PicGamma, PicBrightness, PicLut, PicReset, PicBack, PicItemCount };
static_assert(PicLut == static_cast<int>(PostFx::Value::LutMix) && PicReset == static_cast<int>(PostFx::Value::Count));

struct MenuState {
	Page page      = Page::Closed;
	int  selected  = 0;
	int  pad       = -1;    // Pad and PadMapping pages: the pad's SDL joystick id
	bool all_games = false; // Pad and PadMapping pages: the layer for every game instead of this game's
};

std::mutex            g_mutex;
MenuState             g_state;
std::atomic<bool>     g_open {false};
std::atomic<uint64_t> g_revision {0};
std::string g_cheat_message;

// Window thread only: Share and Options held, for the combination.
bool g_back_down  = false;
bool g_start_down = false;

MenuState GetState() {
	std::scoped_lock lock(g_mutex);
	return g_state;
}

void SetState(MenuState state) {
	{
		std::scoped_lock lock(g_mutex);
		g_state = state;
	}
	g_open.store(state.page != Page::Closed, std::memory_order_release);
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

int ItemCount(const MenuState& state);

// ---- Render and output resolution for the next start (per game, the menu file) ----
// The run script (kytyps5-run.sh) passes what this title offers: KYTY_MENU_RENDER_PRESETS (presets it has render
// patches for, or the title-defaults' checked list), KYTY_MENU_OUTPUT_HLX (HLX's output heights) and
// KYTY_MENU_OUTPUT_GAME (heights the title was checked at with its own upscaler, told through VideoOutGetOutputStatus).
// A title whose dynamic-resolution table is mapped takes every Kyty preset. The first choice is always the game's own
// size (no line in the menu file: as on a PS5); nothing lower is chosen unless the player picks it.
constexpr const char* kPresetKeys[] = {"dynamic", "dlaa", "ultra_quality", "quality", "balanced", "performance", "ultra_performance"};
static_assert(std::size(kPresetKeys) == static_cast<size_t>(NativeUpscaler::Preset::Custom));

struct NextStart {
	bool        loaded = false;
	std::string preset; // KYTY_UPSCALE_PRESET line ("" none: the game's own size)
	std::string output; // KYTY_UPSCALE_OUTPUT line ("" none: the 4K the PS5 reports)
	std::string hlx_backend; // KYTY_HLX_BACKEND line ("" none: the env file's, else D3D12)
	std::string render; // KYTY_RENDER_RESOLUTION line ("" none: the title default; loader/renderResolution.h)
};
std::mutex g_next_mutex;
NextStart  g_next;

// Window thread; the menu file's player choices, read once.
NextStart NextStartChoice() {
	std::scoped_lock lock(g_next_mutex);
	if (!g_next.loaded) {
		g_next.loaded = true;
		const char* path = std::getenv("KYTY_MENU_SETTINGS");
		if (FILE* f = path != nullptr && path[0] != '\0' ? std::fopen(path, "r") : nullptr) {
			char line[256];
			while (std::fgets(line, sizeof(line), f) != nullptr) {
				std::string l(line);
				while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
				if (l.rfind("KYTY_UPSCALE_PRESET=", 0) == 0) g_next.preset = l.substr(20);
				if (l.rfind("KYTY_UPSCALE_OUTPUT=", 0) == 0) g_next.output = l.substr(20);
				if (l.rfind("KYTY_HLX_BACKEND=", 0) == 0) g_next.hlx_backend = l.substr(17);
				if (l.rfind("KYTY_RENDER_RESOLUTION=", 0) == 0) g_next.render = l.substr(23);
			}
			std::fclose(f);
		}
		if (g_next.output == "2160" || g_next.output == "2160p") g_next.output.clear();
	}
	return g_next;
}

std::vector<std::string> SplitList(const char* v) {
	std::vector<std::string> out;
	std::string              cur;
	for (const char* c = v != nullptr ? v : ""; ; c++) {
		if (*c == ',' || *c == '\0') {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
			if (*c == '\0') break;
		} else {
			cur += *c;
		}
	}
	return out;
}

// The preset in effect without a player's line (KYTY_MENU_RENDER_DEFAULT: the title-defaults' preset where it applies,
// e.g. Ghost of Yotei's quality); "" none, the game's own size.
std::string RenderDefault() {
	const char* v = std::getenv("KYTY_MENU_RENDER_DEFAULT");
	return v != nullptr ? v : "";
}

// "" first (no line: the title default, else the game's own size), then the presets this title offers. A mapped
// dynamic-resolution table also takes "dynamic" (the game's own resolution changes, as on a PS5) when a title default
// would otherwise fix it.
std::vector<std::string> RenderChoices() {
	std::vector<std::string> out {""};
	if (NativeUpscaler::RenderTableMapped()) {
		if (!RenderDefault().empty() && RenderDefault() != "dynamic") out.push_back("dynamic");
		out.insert(out.end(), std::begin(kPresetKeys) + 1, std::end(kPresetKeys));
	} else {
		for (const auto& p: SplitList(std::getenv("KYTY_MENU_RENDER_PRESETS"))) {
			if (std::find(std::begin(kPresetKeys) + 1, std::end(kPresetKeys), p) != std::end(kPresetKeys)) out.push_back(p);
		}
	}
	return out;
}

// "" first (4K), then the heights the upscaler of the next start offers (the Upscaling page's, kept in the menu file).
std::vector<std::string> OutputChoices() {
	std::vector<std::string> out {""};
	const bool hlx = NativeUpscaler::TitleSupported() && NativeUpscaler::CurrentSettings().upscaler != NativeUpscaler::UpscalerKind::Game;
	for (const auto& h: SplitList(std::getenv(hlx ? "KYTY_MENU_OUTPUT_HLX" : "KYTY_MENU_OUTPUT_GAME"))) {
		if (h == "1800" || h == "1440" || h == "1080") out.push_back(h);
	}
	return out;
}

std::string RenderChoiceName(const std::string& p) {
	if (p.empty()) {
		const std::string d = RenderDefault();
		return d.empty() || d == "dynamic" ? std::string("The game's own") : "Title default (" + RenderChoiceName(d) + ")";
	}
	if (p == "dynamic") return "The game's own (dynamic)";
	for (int i = 1; i < static_cast<int>(std::size(kPresetKeys)); i++) {
		if (p == kPresetKeys[i]) return NativeUpscaler::PresetName(static_cast<NativeUpscaler::Preset>(i));
	}
	return p;
}

std::string OutputChoiceName(const std::string& h) {
	if (h.empty()) return "4K (the game's own)";
	if (h == "1800") return "3200 x 1800";
	if (h == "1440") return "2560 x 1440";
	if (h == "1080") return "1920 x 1080";
	return h;
}

// ---- Render resolution: Game / Scale / Fixed (loader/renderResolution.h), one choice per game in the menu file ----
// KYTY_RENDER_RESOLUTION. Backends:
// - GTA VI 01.002.001 with KYTY_LIVE_RENDER_SCALE (loader/liveRenderScale.h), its own TAA: live, through the title's own
//   graphics reset (a short pause). Scale is a percent of the scale the game started with (its own: 2560 x 1440 at the
//   4K output, as on a PS5), Fixed a height at the output; both up to what its render memory plan takes (2560 x 1440
//   at 4K: 728 MiB asserts above it; the ultra-quality preset's patch raises it). It has no graphics modes that change
//   it. The same with HLX and FSR 3.1 (Kyty), live (RrWhich).
// - A mapped dynamic-resolution table (Ghost of Yotei): the level override (nativeUpscaler.cpp). Scale is a percent of
//   the best level the game's current graphics mode allows, Fixed a height; both upper limits (the mode can clamp
//   them). Live with the game's own FSR3 at the 4K output; with HLX or FSR 3.1 (Kyty) for the next start: a level change
//   restarts their helper, which sizes its textures and network for the render size.
// - Wolverine 01.001.005 (loader/renderStepTable.h): the game's own fixed path holds a step of its resolution table
//   against its DRS. Live with any upscaler. Scale is a percent of the current graphics mode's best step, Fixed a height
//   of that mode's steps (the rows offer the heights the mode reaches); a change of mode is followed. Another version
//   of the game: the rows say they are not available.
// - Demon's Souls 01.007.000 and Gran Turismo 7 01.710.000 (loader/renderModeTable.h): the render size is written at
//   start (next start here). Demon's Souls: Scale is a percent of the Performance mode's 1440p (Cinematic keeps native
//   4K), Fixed a height in both modes. GT7: Scale of its 2160p, Fixed up to 2160p.
// - Saros 01.005.002 (loader/renderDrsBounds.h): Unreal Engine's dynamic-resolution bounds, live. Scale scales both
//   bounds (the game's 900..1296p), Fixed sets the upper bound (an upper limit: the engine's heuristic can render less).
// - Astro Bot 01.019.000 (loader/renderFixedTier.h): the game's own Fixed Resolution setting holds one of its tiers
//   (2160, 1872, 1368p), live; the heights between them resize tier 3 at start (next start here). No Scale (the game's
//   own size is a range that changes with the scene).
// No line (the title default) shows as what it is: the game's own size for GTA VI and Wolverine, Ghost of Yotei's
// title-default preset as a Fixed height. A title with no backend has no such rows.
namespace RR = RenderResolution;
enum class RrBackend : uint8_t { None, Gta, Table, Step, Mode, Bounds, Tier };
void SaveMenuChoice();

// GTA VI's live render scale with every upscaler (it was the game's own TAA only, as not yet checked with HLX). The
// scale goes through the game's own setter and graphics reset, so whatever runs after the TAA pass gets the new size
// with the next frame: HLX DLSS re-creates its feature for a new size (hlx_dlss_ngx.h Ensure), HLX FSR 4 and FSR 3.1
// (Kyty) are created for 3840 x 2160 and take any size below it per dispatch (hlx_server.cpp). The render preset row
// (next start) is gone for GTA VI with it: Game is the size the game started with, its render preset patch's when one
// was applied.
RrBackend RrWhich() {
	if (Loader::LiveRenderScale::Active()) return RrBackend::Gta;
	if (Loader::RenderStepTable::State().status != 0) return RrBackend::Step;
	if (Loader::RenderModeTable::State().status != 0) return RrBackend::Mode;
	if (Loader::RenderDrsBounds::State().status != 0) return RrBackend::Bounds;
	if (Loader::RenderFixedTier::State().status != 0) return RrBackend::Tier;
	return NativeUpscaler::RenderTableMapped() ? RrBackend::Table : RrBackend::None;
}

bool TableAt4k() {
	const auto o = NativeUpscaler::OutputSize();
	return o.first == 3840 && o.second == 2160;
}

bool RrLive(RrBackend b) {
	return b == RrBackend::Gta || b == RrBackend::Step || b == RrBackend::Bounds || b == RrBackend::Tier ||
	       (b == RrBackend::Table && NativeUpscaler::CurrentSettings().upscaler == NativeUpscaler::UpscalerKind::Game && TableAt4k());
}

// What a backend offers now, and what a choice comes to.
struct RrView {
	RrBackend        backend = RrBackend::None;
	bool             live = false, drs = false, hlx = false;
	std::vector<int> scales, heights; // the offered steps, largest first
	int              output_h = 2160, target_h = 2160;
	int              ps5_h    = 0; // the game's own size (GTA VI), the mode's best (a table, once seen); 0 unknown
	double           game = 0, max = 0; // GTA VI: the setter's scale at start, the memory plan's limit
	int              best = -1, top = 0; // a table: the mode's best level (-1 unknown), the target's top level
	bool             unavailable = false; // Wolverine / Demon's Souls of another version: the rows say so
	bool             mode_known  = false; // Wolverine: the game's graphics mode was read
	RR::StepMode     steps;               // Wolverine: the current mode's step range
	int              now_h = 0;           // Wolverine: the render height now (0 unknown)
	int              patched_h = 0;       // Astro Bot: tier 3 resized to this height at this start (0: not)
};

// GTA VI's output height: the render height over the scale that made it (1440 / 0.6667 = 2160). Not
// NativeUpscaler::OutputSize(): with the game's own TAA that is the TAA's output, i.e. the render size itself, and every
// height on the rows came out scaled twice (the box, 2026-12-12: "PS5 renders 960p", Fixed 720p rendered 1200p). Read
// only while no change is being applied (Scale() is the one asked for, RenderSize() the one in use); the last good
// value is kept meanwhile.
int GtaOutputHeight() {
	namespace Live = Loader::LiveRenderScale;
	static std::atomic<int> last {0};
	const auto  r = Live::RenderSize();
	const float s = Live::Scale();
	if (!Live::Busy() && r.second != 0 && s > 0.0f) last = static_cast<int>(std::lround(r.second / static_cast<double>(s)));
	const int h = last;
	return h > 0 ? h : 2160;
}

RrView RrViewNow() {
	namespace Live = Loader::LiveRenderScale;
	RrView v;
	v.backend = RrWhich();
	v.live    = RrLive(v.backend);
	if (v.backend == RrBackend::Gta) {
		v.output_h = v.target_h = GtaOutputHeight();
		v.game     = Live::GameScale();
		v.max      = Live::MaxScale();
		v.ps5_h    = RR::HeightOf(Live::Ps5Scale(), v.output_h);
		v.scales   = RR::ScaleSteps(RR::MaxPercent(v.game, v.max));
		v.heights  = RR::FixedHeights(RR::HeightOf(v.max, v.output_h));
	} else if (v.backend == RrBackend::Table) {
		const auto s = NativeUpscaler::CurrentSettings();
		v.drs        = true;
		v.hlx        = s.upscaler != NativeUpscaler::UpscalerKind::Game;
		v.target_h   = v.hlx && (s.output_h == 1800 || s.output_h == 1440) ? s.output_h : 2160;
		v.top        = (2160 - v.target_h) / 72;
		v.ps5_h      = NativeUpscaler::RenderResolutionState().mode_best_h;
		v.best       = v.ps5_h > 0 ? RR::LevelForHeight(v.ps5_h) : -1;
		v.scales     = RR::ScaleSteps(100); // the mode's best is the top
		v.heights    = RR::FixedHeights(v.target_h);
	} else if (v.backend == RrBackend::Step) {
		const auto i  = Loader::RenderStepTable::State();
		v.unavailable = i.status != 1;
		v.mode_known  = i.ready;
		// Before the game has set its mode: every step it has (both modes' together: sel 0's 0..8).
		v.steps   = i.ready ? RR::StepMode {i.base, i.count, i.offset} : RR::StepMode {0, RR::kStepCount, 0};
		v.scales  = RR::ScaleSteps(100); // the mode's best step is the top
		v.heights = RR::StepHeightsOf(v.steps);
		v.ps5_h   = i.ready ? RR::StepHeight(i.base) : 0;
		v.now_h   = RR::StepHeight(i.step);
	} else if (v.backend == RrBackend::Mode) {
		const auto i  = Loader::RenderModeTable::State();
		v.unavailable = i.status != 1;
		v.scales      = RR::ScaleSteps(i.max_scale);
		v.heights     = RR::FixedHeights(i.max_h);
		v.ps5_h       = i.base_h;
		v.now_h       = i.height > 0 ? i.height : i.base_h; // (Demon's Souls: the Performance mode's, as started)
	} else if (v.backend == RrBackend::Bounds) {
		const auto i  = Loader::RenderDrsBounds::State();
		v.unavailable = i.status != 1;
		v.drs         = true;
		v.scales      = std::vector<int>(std::begin(RR::kScaleSteps), std::end(RR::kScaleSteps));
		v.heights     = RR::FixedHeights(2160);
		v.ps5_h       = static_cast<int>(std::lround(2160.0 * Loader::RenderDrsBounds::kGameMax / 100.0)); // 1296
		v.now_h       = i.max > 0 ? static_cast<int>(std::lround(2160.0 * i.max / 100.0)) : 0;           // the upper bound now
	} else if (v.backend == RrBackend::Tier) {
		const auto i  = Loader::RenderFixedTier::State();
		v.unavailable = i.status != 1;
		v.heights     = std::vector<int>(std::begin(RR::kTierOffered), std::end(RR::kTierOffered)); // (no Scale: v.scales empty)
		v.ps5_h       = 1368; // the PS5's gameplay cap (tier 2)
		v.patched_h   = i.patched_h;
		v.now_h       = RR::TierHeight(i.tier, i.patched_h);
	}
	return v;
}

// The choice the rows show: the menu file's line, else the title default as what it is.
struct RrShown {
	RR::Choice c;
	bool       title_default = false;
};
RrShown RrShownChoice(const RrView& v) {
	RrShown s;
	s.c = RR::Parse(NextStartChoice().render.c_str());
	if (s.c.kind != RR::Kind::Default) return s;
	s.title_default = true;
	s.c.kind        = RR::Kind::Game;
	const std::string d = RenderDefault(); // Ghost of Yotei's title-default preset (KYTY_MENU_RENDER_DEFAULT)
	for (int i = 1; v.backend == RrBackend::Table && i < static_cast<int>(std::size(kPresetKeys)); i++) {
		if (d == kPresetKeys[i]) {
			const int level = NativeUpscaler::PresetLevel(static_cast<NativeUpscaler::Preset>(i));
			if (level >= 0) s.c = {RR::Kind::Fixed, RR::LevelHeight(level)};
		}
	}
	return s;
}

// The render height a choice comes to (0: not known yet: Scale before the mode's best size was seen).
int RrHeight(const RrView& v, const RR::Choice& c) {
	if (v.backend == RrBackend::Gta) return RR::HeightOf(RR::ScaleFor(c, v.game, v.max, v.output_h), v.output_h);
	if (v.backend == RrBackend::Step) return v.mode_known || c.kind == RR::Kind::Fixed ? RR::StepHeight(RR::StepFor(c, v.steps)) : 0;
	if (v.backend == RrBackend::Mode) return RR::ModeTableHeight(c, v.ps5_h);
	if (v.backend == RrBackend::Tier) return c.kind == RR::Kind::Fixed ? c.value : 0;
	if (v.backend == RrBackend::Bounds) {
		const auto b = Loader::RenderDrsBounds::BoundsFor(static_cast<int>(c.kind), c.value, false);
		return b.max > 0 ? static_cast<int>(std::lround(2160.0 * b.max / 100.0)) : 0;
	}
	if (v.backend != RrBackend::Table || c.kind == RR::Kind::Game || c.kind == RR::Kind::Default) return 0;
	if (c.kind == RR::Kind::Scale && v.best < 0) return 0;
	return RR::LevelHeight(RR::LevelFor(c, v.best, v.top));
}

std::string RrValueText(const RrView& v, const RrShown& s) {
	if (v.unavailable) return "Not available for this version";
	const int h = RrHeight(v, s.c);
	std::string t;
	if (h == 0) {
		t = std::to_string(s.c.value) + " % of the mode's best size";
	} else {
		t = RR::ValueLabel(s.c, h, v.drs, v.ps5_h, v.hlx ? RR::DlssName(h, v.target_h) : nullptr);
	}
	if (v.backend == RrBackend::Step && s.c.kind == RR::Kind::Scale && s.c.value > 100) t += " \xc2\xb7 the mode's best: no more";
	if (v.backend == RrBackend::Tier && s.c.kind == RR::Kind::Fixed && RR::TierNow(s.c.value, v.patched_h) < 0) t += " \xc2\xb7 next start";
	if (s.title_default) t += " \xc2\xb7 title default";
	return "< " + t + " >";
}

std::string RrStatus(const RrView& v) {
	namespace Live = Loader::LiveRenderScale;
	if (v.backend == RrBackend::Gta) {
		std::string st = RR::StatusLine("", v.ps5_h, false, 0, 0, static_cast<int>(Live::RenderSize().second));
		return Live::Busy() ? st + " \xc2\xb7 applying" : st;
	}
	if (v.backend == RrBackend::Tier) { // the tier in use now
		if (v.unavailable) return "This version of the game is not the one its resolution controls were found in.";
		const auto i = Loader::RenderFixedTier::State();
		if (!i.ready) return "Waiting for the game's settings";
		std::string st = RR::StatusLine("", v.ps5_h, true, 0, 0, v.now_h);
		if (v.patched_h > 0) st += " \xc2\xb7 tier 3 is " + std::to_string(RR::TierWidth(3, v.patched_h)) + "x" + std::to_string(v.patched_h) + " this start";
		return i.held ? st + " \xc2\xb7 held" : st;
	}
	if (v.backend == RrBackend::Bounds) { // the engine's bounds now: its heuristic renders inside them
		if (v.unavailable) return "This version of the game is not the one its resolution controls were found in.";
		const auto i = Loader::RenderDrsBounds::State();
		if (!i.ready) return "Waiting for the game's resolution settings";
		std::string st = RR::StatusLine("", v.ps5_h, true, static_cast<int>(std::lround(2160.0 * Loader::RenderDrsBounds::kGameMin / 100.0)),
		                                v.ps5_h, 0);
		st += " \xc2\xb7 now " + std::to_string(static_cast<int>(std::lround(2160.0 * i.min / 100.0))) + "-" + std::to_string(v.now_h) + "p";
		return i.held ? st + " \xc2\xb7 held" : st;
	}
	if (v.backend == RrBackend::Mode) { // at start only: what this start renders
		if (v.unavailable) return "This version of the game is not the one its resolution controls were found in.";
		const auto i   = Loader::RenderModeTable::State();
		const bool gt7 = i.game == Loader::RenderModeTable::Game::Gt7;
		if (i.height == 0) {
			return gt7 ? "This start: the game's own size (3840x2160, checkerboard)"
			           : "This start: the game's own sizes (Performance 2560x1440, Cinematic 3840x2160)";
		}
		return "This start: " + std::to_string(i.width) + "x" + std::to_string(i.height) +
		       (gt7 ? std::string(" (checkerboard)") :
		        i.every_mode ? std::string(" in the Performance and Cinematic modes") : std::string(" in the Performance mode (Cinematic 3840x2160)"));
	}
	if (v.backend == RrBackend::Step) { // the mode's range: the game's DRS moves inside it, a choice holds one step
		if (v.unavailable) return "This version of the game is not the one its resolution controls were found in.";
		if (!v.mode_known) return "Waiting for the game's graphics mode";
		const auto i = Loader::RenderStepTable::State();
		std::string st = RR::StatusLine("", v.ps5_h, true, RR::StepHeight(RR::StepBottom(v.steps)), v.ps5_h, v.now_h);
		return i.held ? st + " \xc2\xb7 held" : st;
	}
	const auto i  = NativeUpscaler::RenderResolutionState();
	std::string st = RR::StatusLine("", i.mode_best_h, true, i.game_lo_h, i.game_hi_h, i.now_h);
	if (i.probing) st += std::string(st.empty() ? "" : " \xc2\xb7 ") + "finding the mode's best size";
	return st;
}

// Applies a choice now where the backend is live (Game: the game's own size; a table's Scale after a probe).
void RrApply(const RrView& v, const RR::Choice& c) {
	if (v.backend == RrBackend::Gta) {
		Loader::LiveRenderScale::Request(static_cast<float>(RR::ScaleFor(c, v.game, v.max, v.output_h)));
	} else if (v.backend == RrBackend::Table) {
		NativeUpscaler::RenderResolutionSet(static_cast<int>(c.kind), c.value, v.live);
	} else if (v.backend == RrBackend::Step) {
		Loader::RenderStepTable::Request(static_cast<int>(c.kind), c.value);
	} else if (v.backend == RrBackend::Mode) {
		Loader::RenderModeTable::Request(static_cast<int>(c.kind), c.value); // (the next start's)
	} else if (v.backend == RrBackend::Bounds) {
		Loader::RenderDrsBounds::Request(static_cast<int>(c.kind), c.value);
	} else if (v.backend == RrBackend::Tier) {
		Loader::RenderFixedTier::Request(static_cast<int>(c.kind), c.value);
	}
}

// Left / Right on the two rows. The first row's new kind starts at the size rendered now (Game: the game's own), so
// switching it changes as little as possible; the second row steps the value (no wrap: each step is one change of the
// render size). Written to the menu file at once, applied now where live.
void StepRenderResolution(UpscalingItem item, int step) {
	namespace Live   = Loader::LiveRenderScale;
	const RrView  v  = RrViewNow();
	if (v.backend == RrBackend::None || v.unavailable) return;
	const RrShown s  = RrShownChoice(v);
	RR::Choice    to = s.c;
	if (item == UpItemRenderMode) {
		to.kind = RR::StepKind(s.c.kind, step);
		if (to.kind == RR::Kind::Scale && v.scales.empty()) to.kind = RR::StepKind(to.kind, step); // (Astro Bot: Fixed only)
		int now_h = 0, now_pct = 100;
		if (v.backend == RrBackend::Gta) {
			now_h   = RR::HeightOf(Live::Scale(), v.output_h);
			now_pct = v.game > 0 ? static_cast<int>(std::lround(Live::Scale() / v.game * 100.0)) : 100;
		} else if (v.backend == RrBackend::Step || v.backend == RrBackend::Mode || v.backend == RrBackend::Bounds ||
		           v.backend == RrBackend::Tier) {
			now_h   = v.now_h > 0 ? v.now_h : (v.heights.empty() ? 0 : v.heights.front());
			now_pct = v.ps5_h > 0 && v.now_h > 0 ? static_cast<int>(std::lround(100.0 * v.now_h / v.ps5_h)) : 100;
		} else {
			const auto i = NativeUpscaler::RenderResolutionState();
			now_h        = i.now_h > 0 ? i.now_h : v.target_h;
			now_pct      = i.mode_best_h > 0 && i.now_h > 0 ? static_cast<int>(std::lround(100.0 * i.now_h / i.mode_best_h)) : 100;
		}
		to.value = to.kind == RR::Kind::Scale ? RR::Snap(v.scales, now_pct) : to.kind == RR::Kind::Fixed ? RR::Snap(v.heights, now_h) : 0;
	} else if (s.c.kind == RR::Kind::Scale) {
		to.value = RR::StepValue(v.scales, s.c.value, step);
	} else if (s.c.kind == RR::Kind::Fixed) {
		to.value = RR::StepValue(v.heights, s.c.value, step);
	}
	if (to == s.c) return;
	{
		NextStartChoice(); // loaded before the change
		std::scoped_lock lock(g_next_mutex);
		g_next.render = RR::Key(to);
	}
	SaveMenuChoice();
	RrApply(v, to);
}

// HLX DLSS backend (next start): KYTY_HLX_BACKEND in the menu file, read by the run script (the game's env file wins
// over it). Offered when the helper has the Vulkan route: the run script's KYTY_MENU_HLX_VULKAN is 1, or "built" when
// HelixSR's Vulkan kernels are built already. No line until the player picks a value.
bool HlxBackendOffered() {
	const char* v = std::getenv("KYTY_MENU_HLX_VULKAN");
	return NativeUpscaler::TitleSupported() && v != nullptr && v[0] != '\0';
}

std::string HlxBackendNext() { // "vulkan", or anything else (D3D12)
	const NextStart next = NextStartChoice();
	const char*     v    = std::getenv("KYTY_HLX_BACKEND");
	return !next.hlx_backend.empty() ? next.hlx_backend : v != nullptr ? v : "";
}

// The note under the Upscaling page's rows for the selected row ("" none).
std::string UpscalingNote(UpscalingItem item) {
	if (item == UpItemUpscaler) {
		return Loader::LiveRenderScale::Active()
		           ? "Changes from the next frame; kept for the next start. The render size stays the Render resolution rows' "
		             "with every upscaler."
		           : "Changes from the next frame; kept for the next start.";
	}
	if (item == UpItemSharpness) {
		return "Used by FSR 3.1 (Kyty) only: the game's TAA and HLX keep their own. Changes now; kept for the next start.";
	}
	if (item == UpItemFlipRate) {
		return "On: each game frame stays on screen for 2 (or 3) refreshes, at most 30 (20) frames a second at 60 Hz. Changes "
		       "now; kept for the next start.";
	}
	if (item == UpItemHlxBackend) {
		const char* v = std::getenv("KYTY_MENU_HLX_VULKAN");
		return std::string("For HLX DLSS, from the next start (the game's env file wins over this row). D3D12 is the default and the "
		                   "faster one (HLX DLSS 4.4 ms a frame against 5.4 ms on Vulkan, GTA VI at 4K). ") +
		       (v != nullptr && std::string(v) == "built" ? "HelixSR's Vulkan kernels are built already."
		                                                  : "The first start with Vulkan builds HelixSR's Vulkan kernels before the game "
		                                                    "starts: about 23 minutes, once.");
	}
	if (item == UpItemRenderMode || item == UpItemRenderValue) {
		const RrView v = RrViewNow();
		std::string  n = "Game: what the game renders on a PS5. Scale: a share of that. Fixed: one height in every mode. Kept for "
		                 "the next start. ";
		if (v.backend == RrBackend::Step && v.unavailable) {
			return "Not available for this version of the game: its resolution controls were found in 01.001.005.";
		}
		if (v.backend == RrBackend::Tier && v.unavailable) {
			return "Not available for this version of the game: its resolution controls were found in 01.019.000.";
		}
		if (v.backend == RrBackend::Tier) {
			return "Game: the game's own dynamic resolution (up to 1368p in a level on a PS5, 1872p and more in menus). Fixed: one "
			       "render size in every scene (the game's own Fixed Resolution setting). Kept for the next start. 2160, 1872 and "
			       "1368p are the game's own sizes and change now (the game rebuilds its render targets: a short pause); the sizes "
			       "between them resize one of the game's sizes when it starts: from the next start. The output stays 4K.";
		}
		if (v.backend == RrBackend::Bounds && v.unavailable) {
			return "Not available for this version of the game: its resolution controls were found in 01.005.002.";
		}
		if (v.backend == RrBackend::Bounds) {
			return n + "Changes now. The game's resolution is dynamic (900p to 1296p on a PS5): Fixed sets the upper limit, Scale "
			           "moves both limits. Above 1296p the game allocates larger render buffers once. The output stays 4K; the "
			           "game's own TSR scales up.";
		}
		const bool gt7 = v.backend == RrBackend::Mode && Loader::RenderModeTable::State().game == Loader::RenderModeTable::Game::Gt7;
		if (v.backend == RrBackend::Mode && v.unavailable) {
			return std::string("Not available for this version of the game: its resolution controls were found in ") +
			       (gt7 ? "01.710.000." : "01.007.000.");
		}
		if (gt7) {
			return n + "From the next start: the game sizes its render targets when it starts. Its own size is 3840x2160 "
			           "(checkerboard); smaller sizes only, the output stays 4K. Photo mode and Scapes keep their own sizes.";
		}
		if (v.backend == RrBackend::Mode) {
			return n + "From the next start: the game sizes its render targets when it starts. Scale: a share of the Performance "
			           "mode's 1440p (the Cinematic mode keeps native 4K). Fixed: that height in the Performance and the Cinematic "
			           "mode. The output stays 4K; the game's own TAA scales up.";
		}
		if (v.backend == RrBackend::Step) {
			n += "Changes now. The game's resolution is dynamic within its graphics mode's range; Scale and Fixed hold one step of "
			     "it (Fixed: the mode's nearest height not above the one chosen), and follow a change of mode.";
		} else if (v.backend == RrBackend::Gta) {
			n += "Changes now, through the game's own graphics reset (a short pause). Up to " + std::to_string(v.heights.empty() ? 0 : v.heights.front()) +
			     "p: the game plans its render memory at start.";
		} else if (v.backend == RrBackend::Table) {
			n += "The game's resolution is dynamic: the value is an upper limit, and its graphics mode can allow less; Scale follows the "
			     "mode. ";
			n += v.live ? "Changes now." :
			     !TableAt4k() ? "Applies at the 4K output only." :
			                    "With HLX or FSR 3.1 (Kyty) it applies at the next start: a change during play would restart the upscaler.";
		}
		return n;
	}
	if (item == UpItemRender && Loader::LiveRenderScale::Active()) {
		return "With HLX the render size is the render preset's, from the next start. With the game's own TAA the Render resolution "
		       "rows take its place and change it during play.";
	}
	return "";
}

// The Upscaling page's rows in order: the upscaler rows for a title with a profile, the Render resolution rows for a
// title with a backend for them (the value row unless Game), else the render preset row (next start) when the title
// offers more than its own size, the output resolution row, Back.
std::vector<UpscalingItem> UpscalingItems() {
	std::vector<UpscalingItem> v;
	if (NativeUpscaler::TitleSupported()) v = {UpItemUpscaler, UpItemSharpness, UpItemFrameGen, UpItemFlipRate};
	if (const RrView rv = RrViewNow(); rv.backend != RrBackend::None) {
		v.push_back(UpItemRenderMode);
		if (!rv.unavailable && RrShownChoice(rv).c.kind != RR::Kind::Game) v.push_back(UpItemRenderValue);
	} else if (RenderChoices().size() > 1) {
		v.push_back(UpItemRender);
	}
	if (OutputChoices().size() > 1 || !NextStartChoice().output.empty()) v.push_back(UpItemOutput);
	if (HlxBackendOffered()) v.push_back(UpItemHlxBackend);
	v.push_back(UpItemBack);
	return v;
}

// The Upscaling page's index of `selected`: UpItemBack past the upscaling rows (Picture entry, graphics settings, Back).
UpscalingItem UpscalingItemAt(int selected) {
	const auto v = UpscalingItems();
	return v[static_cast<size_t>(std::clamp(selected, 0, static_cast<int>(v.size()) - 1))];
}

// The Upscaling page's row that opens the Picture page: right after the upscaling rows, on every title.
int PictureEntryRow() {
	return static_cast<int>(UpscalingItems().size()) - 1;
}

// The title's graphics settings rows on the Upscaling page, after the Picture entry and before Back: one per setting
// and the GraphicsAction rows; none for a title without graphics settings.
int GraphicsRowCount() {
	const auto snap = Loader::GraphicsSettings::Snapshot();
	return snap.active ? static_cast<int>(snap.settings.size()) + static_cast<int>(GfxActionCount) : 0;
}

// The graphics settings row at the Upscaling page's `selected`, -1 for an upscaling row or Back.
int GraphicsRowAt(int selected) {
	const int row = selected - PictureEntryRow() - 1;
	return row >= 0 && row < GraphicsRowCount() ? row : -1;
}

int ItemCount(Page page) {
    if (page == Page::Upscaling) {
        return static_cast<int>(UpscalingItems().size()) + 1 + GraphicsRowCount(); // and the Picture entry
    }
    if (page == Page::Cheats) {
        return static_cast<int>(Loader::GamePatch::ListCheats().size()) + 1; // Back
    }
    if (page == Page::Picture) {
        return static_cast<int>(PicItemCount);
    }
    if (page == Page::Controllers) {
        return ReadPadRows().Count();
    }
    return page == Page::ConfirmExit || page == Page::ConfirmRestart ? static_cast<int>(ConfirmItemCount) :
                                                                      static_cast<int>(MainItemCount);
}

// The player after (step 1) or before (-1) `player` (-1: none), skipping the keyboard's own player.
int StepPlayer(int player, int step) {
    const int own = Libs::Controller::KeyboardPlayerSetting() - 1; // -1 when the keyboard is shared
    int       p   = player < 0 ? (step > 0 ? -1 : 0) : player;
    for (int i = 0; i < Config::MAX_PLAYERS; i++) {
        p = (p + step + Config::MAX_PLAYERS) % Config::MAX_PLAYERS;
        if (p != own) {
            return p;
        }
    }
    return -1;
}

// Controllers page: Left / Right on a pad's row moves it to another player; the pad keeps that player until it
// disconnects. Cross on a pad's row opens its page (Cross on its Player row makes it player 1). Cross or Left / Right
// on the keyboard row moves the keyboard.
void ActivateControllers(int selected, int step) {
    const PadRows rows = ReadPadRows();
    if (selected < rows.n) {
        const auto& e      = rows.pads[static_cast<size_t>(selected)];
        const int   player = step == 0 ? 0 : StepPlayer(e.player, step);
        if (player >= 0) {
            (void)Libs::Controller::PadAssign(e.id, player);
        }
    } else if (selected == rows.Keyboard()) {
        Libs::Controller::CycleKeyboardPlayer();
    }
}

// A pad's page (Cross on its row of the Controllers page): its player, its kind's strengths and button mapping. The
// strengths and the mapping belong to the kind (every Steam Controller, every DualSense, ...) and are saved at once
// (libs/padProfiles.h).
namespace Profiles = Libs::Controller::PadProfiles;
enum class PadRow : uint8_t { Player, Scope, Vibration, Triggers, GripSpeaker, Speaker, Receiver, Click, Mapping, Back };
constexpr int kVibrationSteps[] = {-1, 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
constexpr int kTriggerSteps[]   = {-1, 0, 25, 50, 75, 100};
constexpr int kSpeakerSteps[]   = {-1, 0, 5, 12, 25, 42, 70, 100, 150, 200};
constexpr int kClickSteps[]     = {-1, 0, 25, 50, 100, 150, 200};

const Libs::Controller::PadEntry* FindPad(const PadRows& rows, int id) {
	for (int i = 0; i < rows.n; i++) {
		if (rows.pads[static_cast<size_t>(i)].id == id) {
			return &rows.pads[static_cast<size_t>(i)];
		}
	}
	return nullptr;
}

std::vector<PadRow> PadPageRows(int id) {
	if (FindPad(ReadPadRows(), id) == nullptr) {
		return {PadRow::Back}; // disconnected
	}
	std::vector<PadRow> rows {PadRow::Player};
	if (!Profiles::Title().empty()) {
		rows.push_back(PadRow::Scope); // this game / every game, as on the mapping page
	}
	rows.push_back(PadRow::Vibration);
	if (Profiles::PadKind(id) == "dualsense") {
		rows.push_back(PadRow::Triggers);
		rows.push_back(PadRow::Speaker);
	}
	if (Profiles::PadKind(id) == "steam") {
		// The pad speaker port on the grips (off by default), then its volume while it is on.
		if (Libs::Controller::SteamGrip::Supported(id)) {
			rows.push_back(PadRow::GripSpeaker);
		}
		if (Libs::Controller::SteamGrip::SpeakerEnabled(id)) {
			rows.push_back(PadRow::Speaker);
		}
		if (Libs::Controller::SteamGrip::OnReceiver(id)) {
			rows.push_back(PadRow::Receiver);
		}
		rows.push_back(PadRow::Click);
	}
	rows.push_back(PadRow::Mapping);
	rows.push_back(PadRow::Back);
	return rows;
}

// Mapping page rows: kScopeRow (this game / every game, when the game is known), indices into Profiles::kSources for
// the buttons and triggers the pad has, kResetRow, kBackRow.
constexpr int kScopeRow = -1;
constexpr int kResetRow = -2;
constexpr int kBackRow  = -3;
std::vector<int> MappingRows(int id) {
	std::vector<int> rows;
	auto*            pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
	if (pad != nullptr && !Profiles::PadKind(id).empty()) {
		if (!Profiles::Title().empty()) {
			rows.push_back(kScopeRow);
		}
		for (int i = 0; i < Profiles::kSourceCount; i++) {
			const auto& source = Profiles::kSources[i];
			if (source.button != SDL_GAMEPAD_BUTTON_INVALID ? SDL_GamepadHasButton(pad, source.button)
			                                                : SDL_GamepadHasAxis(pad, source.axis)) {
				rows.push_back(i);
			}
		}
		rows.push_back(kResetRow);
	}
	rows.push_back(kBackRow);
	return rows;
}

int ItemCount(const MenuState& state) {
	if (state.page == Page::Pad) {
		return static_cast<int>(PadPageRows(state.pad).size());
	}
	if (state.page == Page::PadMapping) {
		return static_cast<int>(MappingRows(state.pad).size());
	}
	return ItemCount(state.page);
}

Profiles::Strength StrengthOf(PadRow row) {
	return row == PadRow::Vibration ? Profiles::Strength::Vibration
	       : row == PadRow::Triggers ? Profiles::Strength::TriggerEffects
	       : row == PadRow::Click    ? Profiles::Strength::TrackpadClick
	                                 : Profiles::Strength::SpeakerVolume;
}

template <size_t N>
int StepIn(const int (&steps)[N], int value, int step) {
	int at = 0;
	for (size_t i = 0; i < N; i++) {
		if (steps[i] == value) {
			at = static_cast<int>(i);
		}
	}
	return steps[(at + step + static_cast<int>(N)) % static_cast<int>(N)];
}

void StepPadRow(const MenuState& state, PadRow row, int step) {
	const int  id    = state.pad;
	const bool title = !state.all_games;
	if (row == PadRow::Scope) {
		MenuState next = state;
		next.all_games = !state.all_games;
		SetState(next);
		return;
	}
	if (row == PadRow::Player) {
		const auto* e = FindPad(ReadPadRows(), id);
		if (e != nullptr) {
			const int player = step == 0 ? 0 : StepPlayer(e->player, step);
			if (player >= 0) {
				(void)Libs::Controller::PadAssign(id, player);
			}
		}
	} else if (row == PadRow::Vibration || row == PadRow::Triggers || row == PadRow::Speaker || row == PadRow::Click) {
		// Steps from the value shown: in this game's scope without its own line, the line for every game.
		const auto strength = StrengthOf(row);
		const int  value    = title ? Profiles::StrengthPercent(id, strength) : Profiles::StrengthPercentIn(id, strength, false);
		const int  s        = step == 0 ? 1 : step;
		const int  next     = row == PadRow::Vibration ? StepIn(kVibrationSteps, value, s)
		                      : row == PadRow::Triggers ? StepIn(kTriggerSteps, value, s)
		                      : row == PadRow::Click    ? StepIn(kClickSteps, value, s)
		                                                : StepIn(kSpeakerSteps, value, s);
		Profiles::SetStrengthPercentIn(id, strength, title, next);
	} else if (row == PadRow::GripSpeaker || row == PadRow::Receiver) {
		constexpr int kSwitchSteps[] = {-1, 0, 1}; // default (env), off, on
		const auto option = row == PadRow::GripSpeaker ? Profiles::Option::GripSpeaker : Profiles::Option::ReceiverMono;
		const int  value  = title ? Profiles::OptionValue(id, option) : Profiles::OptionValueIn(id, option, false);
		Profiles::SetOptionValueIn(id, option, title, StepIn(kSwitchSteps, value, step == 0 ? 1 : step));
		if (row == PadRow::Receiver) {
			Libs::Controller::SteamGrip::Restart(id); // the report format is chosen when the grip sender starts
		}
	}
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

int TargetIndex(const std::string& target) {
	for (int i = 0; i < Profiles::kTargetCount; i++) {
		if (target == Profiles::kTargets[i].target) {
			return i;
		}
	}
	return -1;
}

std::string TargetLabel(const std::string& target) {
	const int i = TargetIndex(target);
	return i >= 0 ? Profiles::kTargets[i].label : target;
}

void StepMappingRow(const MenuState& state, int row, int step) {
	if (row == kScopeRow) {
		MenuState next = state;
		next.all_games = !state.all_games;
		SetState(next);
		return;
	}
	if (row == kResetRow) {
		if (step == 0) {
			Profiles::ResetMapping(state.pad, !state.all_games);
		}
	} else if (row >= 0) {
		const char* source = Profiles::kSources[row].name;
		const auto  at     = std::max(TargetIndex(Profiles::TargetIn(state.pad, source, !state.all_games)), 0);
		const int   n      = Profiles::kTargetCount;
		Profiles::SetTarget(state.pad, source, !state.all_games,
		                    Profiles::kTargets[(at + (step == 0 ? 1 : step) + n) % n].target);
	}
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

std::string CheatMessage() {
    std::scoped_lock lock(g_mutex);
    return g_cheat_message;
}
void SetCheatMessage(std::string message) {
    {
        std::scoped_lock lock(g_mutex);
        g_cheat_message = std::move(message);
    }
    g_revision.fetch_add(1, std::memory_order_acq_rel);
}

const char* MonitoringLabel(int mode) {
	switch (mode) {
		case 1: return "FPS";
		case 2: return "Compact";
		case 3: return "Detailed";
		case 4: return "Machine";
		default: return "Off";
	}
}

void StepMonitoring(int step) {
	SetPerformanceOverlayMode((PerformanceOverlayMode() + step + 5) % 5);
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

// "The game's own" flip rate chosen in the menu (or KYTY_FLIP_RATE=title at start, which is how the menu file keeps
// that choice): saved as KYTY_FLIP_RATE=title, so that a title default (the open-world title's is 1) does not come
// back at the next start. Without it a rate the menu never touched is not written, as before.
bool g_flip_rate_title = [] {
	const char* v = std::getenv("KYTY_FLIP_RATE");
	return v != nullptr && std::string(v) == "title";
}();

// The run script passes KYTY_MENU_SETTINGS (~/.config/KytyPS5-Native/menu/<title id>): the upscaler, frame
// generation and flip rate cap chosen on the Upscaling page are written there, and the next start uses them.
void SaveMenuChoice() {
	const char* path = std::getenv("KYTY_MENU_SETTINGS");
	if (path == nullptr || path[0] == '\0') {
		return;
	}
	using namespace NativeUpscaler;
	static const char* const kUpscaler[] = {"game", "hlx_fsr4", "hlx_dlss_e", "fsr3", "hlx_fsr4_full"};
	static_assert(std::size(kUpscaler) == static_cast<size_t>(UpscalerKind::Count));
	const auto  fg  = FrameGen();
	const char* fgs = fg == FrameGenMode::Off ? "off" : fg == FrameGenMode::Fsr3Dynamic ? "fsr3_dynamic" : "fsr3";
	// The render (KYTY_UPSCALE_PRESET, KYTY_RENDER_RESOLUTION) and output (KYTY_UPSCALE_OUTPUT) lines come from the
	// rows' choice. Other
	// lines are kept as they are; so are the upscaler, frame generation and flip rate lines of a title without an
	// upscaler profile, whose page has no rows for them.
	const bool             supported = TitleSupported();
	const NextStart        next      = NextStartChoice();
	std::vector<std::string> kept;
	if (FILE* old = std::fopen(path, "r")) {
		char line[256];
		while (std::fgets(line, sizeof(line), old) != nullptr) {
			std::string l(line);
			if (l.empty() || l == "\n") continue;
			if (l.back() != '\n') l += '\n';
			const std::string key = l.substr(0, l.find('='));
			if (key == "KYTY_UPSCALE_PRESET" || key == "KYTY_UPSCALE_OUTPUT" || key == "KYTY_HLX_BACKEND" || key == "KYTY_RENDER_RESOLUTION") continue;
			if (supported && (key == "KYTY_UPSCALER" || key == "KYTY_FRAMEGEN" || key == "KYTY_FLIP_RATE" ||
			                  key == "KYTY_UPSCALER_SHARPNESS")) continue;
			if (key.rfind("KYTY_POSTFX_", 0) == 0 && key != "KYTY_POSTFX_LUT") continue; // (PostFx::SaveLines writes them)
			// (the former "Audio reflections" row's lines: AudioPropagation is always on now)
			if (key == "KYTY_AUDIO_PROPAGATION" || key == "KYTY_AUDIO_PROPAGATION_GAIN") continue;
			kept.push_back(l);
		}
		std::fclose(old);
	}
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
	const std::string tmp = std::string(path) + ".new";
	if (FILE* f = std::fopen(tmp.c_str(), "w")) {
		if (supported) {
			std::fprintf(f, "KYTY_UPSCALER=%s\nKYTY_FRAMEGEN=%s\n", kUpscaler[static_cast<int>(CurrentSettings().upscaler)], fgs);
			if (const auto s = CurrentSettings(); s.sharpness >= 0) { // (FSR 3.1 (Kyty)'s RCAS sharpness; without the line: what the game passes)
				if (s.sharpness == 0) {
					std::fprintf(f, "KYTY_UPSCALER_SHARPNESS=off\n");
				} else {
					std::fprintf(f, "KYTY_UPSCALER_SHARPNESS=%d.%d\n", s.sharpness / 10, s.sharpness % 10);
				}
			}
			if (const int flip = VideoOut::VideoOutFlipRateOverride(); flip >= 0) {
				std::fprintf(f, "KYTY_FLIP_RATE=%d\n", flip);
			} else if (g_flip_rate_title) {
				std::fprintf(f, "KYTY_FLIP_RATE=title\n");
			}
		}
		for (const auto& l: kept) {
			std::fputs(l.c_str(), f);
		}
		if (!next.preset.empty()) {
			std::fprintf(f, "KYTY_UPSCALE_PRESET=%s\n", next.preset.c_str());
		}
		if (!next.output.empty()) {
			std::fprintf(f, "KYTY_UPSCALE_OUTPUT=%s\n", next.output.c_str());
		}
		if (!next.hlx_backend.empty()) {
			std::fprintf(f, "KYTY_HLX_BACKEND=%s\n", next.hlx_backend.c_str());
		}
		if (!next.render.empty()) {
			std::fprintf(f, "KYTY_RENDER_RESOLUTION=%s\n", next.render.c_str());
		}
		std::fputs(PostFx::SaveLines().c_str(), f);
		if (std::fclose(f) == 0) {
			std::rename(tmp.c_str(), path);
		}
	}
}

// Upscaling page: the upscaler switches live (next frame). Resolution and preset come from the game's settings in
// the launcher, because the title sizes its frame for them.
void StepUpscaling(UpscalingItem item, int step) {
	using namespace NativeUpscaler;
	if (item == UpItemRenderMode || item == UpItemRenderValue) { // written to the menu file, applied now where live
		StepRenderResolution(item, step);
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemHlxBackend) { // D3D12 <-> Vulkan for the next start, written to the menu file now
		const std::string next = HlxBackendNext() == "vulkan" ? "d3d12" : "vulkan";
		{
			std::scoped_lock lock(g_next_mutex); // (HlxBackendNext loaded the menu file)
			g_next.hlx_backend = next;
		}
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemRender || item == UpItemOutput) { // the next start's choice, written to the menu file now
		const auto choices = item == UpItemRender ? RenderChoices() : OutputChoices();
		{
			NextStartChoice(); // loaded before the change
			std::scoped_lock lock(g_next_mutex);
			std::string&     cur = item == UpItemRender ? g_next.preset : g_next.output;
			const auto       it  = std::find(choices.begin(), choices.end(), cur);
			const int        n   = static_cast<int>(choices.size());
			// A value no longer offered (another upscaler, another wrapper) steps to the first or last choice.
			const int at = it != choices.end() ? static_cast<int>(it - choices.begin()) : (step < 0 ? 0 : n - 1);
			cur          = choices[static_cast<size_t>((at + (step < 0 ? n - 1 : 1)) % n)];
		}
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemFrameGen) { // Off <-> FSR 3 (2x), live: the next flip
		// (Dynamic uses the same memory as 2x and is not offered: development only, KYTY_FRAMEGEN=fsr3_dynamic.)
		const int n = FrameGen() == FrameGenMode::Fsr3Dynamic ? static_cast<int>(FrameGenMode::Count) : static_cast<int>(FrameGenMode::Fsr3Dynamic);
		SetFrameGen(static_cast<FrameGenMode>((static_cast<int>(FrameGen()) + (step < 0 ? n - 1 : 1)) % n));
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemFlipRate) { // live: the game's own -> Off (KYTY_FLIP_RATE 0, every vblank) -> On (1, every 2nd) -> ...
		// Off is 0, not the title's own rate: a title that caps itself (the open-world title asks for 1) would stay capped.
		// The game's own is offered again (issue 14: once changed, the title's rate could not be chosen any more).
		// Every 3rd vblank (2) comes only from KYTY_FLIP_RATE; stepping from it goes on as from 1.
		static constexpr int kRates[] = {-1, 0, 1};
		const int            flip     = VideoOut::VideoOutFlipRateOverride();
		const int            at       = flip < 0 ? 0 : flip == 0 ? 1 : 2;
		const int            next     = kRates[(at + (step < 0 ? 2 : 1)) % 3];
		g_flip_rate_title             = next < 0;
		VideoOut::VideoOutSetFlipRateOverride(next);
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemSharpness) { // FSR 3.1 (Kyty)'s RCAS, live: the game's -> off -> 0.1 -> .. -> 1.0 -> the game's
		auto s      = CurrentSettings();
		const int n = 12; // -1 .. 10
		s.sharpness = (s.sharpness + 1 + (step < 0 ? n - 1 : 1)) % n - 1;
		ApplySettings(s);
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item != UpItemUpscaler) {
		return;
	}
	auto s = CurrentSettings();
	// Game FSR3 -> HLX FSR 4 -> HLX FSR 4 Full -> HLX DLSS (Model E) -> FSR 3.1 (Kyty) -> ...; one whose files are not on
	// this PC (UpscalerAvailable: HLX FSR 4 Full from a release without it) is skipped.
	static const UpscalerKind kOrder[] = {UpscalerKind::Game, UpscalerKind::Hlx, UpscalerKind::HlxFull, UpscalerKind::HlxDlss, UpscalerKind::Fsr3};
	static_assert(std::size(kOrder) == static_cast<size_t>(UpscalerKind::Count));
	const int n = static_cast<int>(std::size(kOrder));
	int       i = static_cast<int>(std::find(std::begin(kOrder), std::end(kOrder), s.upscaler) - std::begin(kOrder)) % n;
	do {
		i = (i + (step < 0 ? n - 1 : 1)) % n;
	} while (!UpscalerAvailable(kOrder[i]));
	s.upscaler = kOrder[i];
	ApplySettings(s);
	SaveMenuChoice();
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

// Picture page: a value steps by its menu step within its range, live (the next frame), and is kept in the menu file.
void StepPicture(int item, int step) {
	if (item < PicSharpen || item > PicLut) {
		return;
	}
	const auto v = static_cast<PostFx::Value>(item);
	if (v == PostFx::Value::LutMix && PostFx::LutPath().empty()) {
		return;
	}
	PostFx::Set(v, PostFx::Get(v) + step * PostFx::RangeOf(v).step);
	SaveMenuChoice();
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}


std::string PictureLabel(PostFx::Value v) {
	using PostFx::Value;
	const int x = PostFx::Get(v);
	char      buf[48];
	switch (v) {
		case Value::Sharpen:
			if (x == 0) return "< Off >";
			std::snprintf(buf, sizeof(buf), "< %d%% >", x);
			break;
		case Value::Deband: {
			static const char* const kLevels[] = {"Off", "Low", "Medium", "High"};
			std::snprintf(buf, sizeof(buf), "< %s >", kLevels[std::clamp(x, 0, 3)]);
			break;
		}
		case Value::Vibrance: std::snprintf(buf, sizeof(buf), x > 0 ? "< +%d >" : "< %d >", x); break;
		case Value::Gamma: std::snprintf(buf, sizeof(buf), "< %.2f >", static_cast<double>(x) / 100.0); break;
		case Value::LutMix:
			if (PostFx::LutPath().empty()) return "no LUT file";
			if (x == 0) return "< Off >";
			std::snprintf(buf, sizeof(buf), "< %d%% >", x);
			break;
		default: std::snprintf(buf, sizeof(buf), "< %d%% >", x); break;
	}
	return buf;
}

void LeaveGame() {
	SDL_Event quit {};
	quit.type = SDL_EVENT_QUIT;
	SDL_PushEvent(&quit);
}

void Back(const MenuState& state);

// Graphics settings row `row` (GraphicsRowAt): Cross or Left / Right on a setting stages the next value; Cross on an
// action runs it.
void ActivateGraphics(int row, int step) {
	namespace Gfx   = Loader::GraphicsSettings;
	const auto snap = Gfx::Snapshot();
	const int  n    = static_cast<int>(snap.settings.size());
	if (!snap.active || row < 0 || row >= n + static_cast<int>(GfxActionCount)) {
		return;
	}
	if (row < n) {
		(void)Gfx::StageStep(snap.settings[static_cast<size_t>(row)].id, step == 0 ? 1 : step);
		return;
	}
	if (step != 0) {
		return;
	}
	switch (row - n) {
		case GfxApply: (void)Gfx::ApplyStaged(nullptr); break;
		case GfxSave: (void)Gfx::SaveConfig(nullptr); break;
		case GfxRestore: (void)Gfx::RestoreGameValues(nullptr); break;
		default: break;
	}
}

void Activate(const MenuState& state) {
	if (state.page == Page::Main) {
		switch (state.selected) {
			case ItemResume: SetState({}); break;
			case ItemMonitoring: StepMonitoring(1); break;
			case ItemUpscaling:
				// Scale on a mapped table: the game's graphics mode may have changed since the last probe.
				if (RrWhich() == RrBackend::Table && RrLive(RrBackend::Table)) NativeUpscaler::RenderResolutionReprobe();
				Loader::GraphicsSettings::RefreshReadbackNow(); // the graphics settings rows: read at the next flip
				SetState({Page::Upscaling, 0});
				break;
            case ItemCheats:
                SetCheatMessage("");
                SetState({Page::Cheats, 0});
                break;
			case ItemControllers: SetState({Page::Controllers, 0}); break;
			case ItemRestart:
				if (RestartExitCode() != 0) SetState({Page::ConfirmRestart, ConfirmExitGame});
				break;
			case ItemExit: SetState({Page::ConfirmExit, ConfirmExitGame}); break;
			default: break;
		}
		return;
	}
	if (state.page == Page::Controllers) {
		const PadRows rows = ReadPadRows();
		if (state.selected >= rows.Back()) {
			SetState({Page::Main, ItemControllers});
		} else if (state.selected < rows.n) {
			SetState({Page::Pad, 0, rows.pads[static_cast<size_t>(state.selected)].id, Profiles::Title().empty()});
		} else {
			ActivateControllers(state.selected, 0);
		}
		return;
	}
	if (state.page == Page::Pad) {
		const auto rows = PadPageRows(state.pad);
		const auto row  = rows[static_cast<size_t>(std::clamp(state.selected, 0, static_cast<int>(rows.size()) - 1))];
		if (row == PadRow::Back) {
			Back(state);
		} else if (row == PadRow::Mapping) {
			SetState({Page::PadMapping, 0, state.pad, state.all_games}); // the scope carries over
		} else {
			StepPadRow(state, row, 0);
		}
		return;
	}
	if (state.page == Page::PadMapping) {
		const auto rows = MappingRows(state.pad);
		const int  row  = rows[static_cast<size_t>(std::clamp(state.selected, 0, static_cast<int>(rows.size()) - 1))];
		if (row == kBackRow) {
			Back(state);
		} else {
			StepMappingRow(state, row, 0);
		}
		return;
	}
    if (state.page == Page::Picture) {
        if (state.selected == PicBack) {
            SetState({Page::Upscaling, PictureEntryRow()});
        } else if (state.selected == PicReset) {
            PostFx::Reset();
            SaveMenuChoice();
            g_revision.fetch_add(1, std::memory_order_acq_rel);
        } else {
            StepPicture(state.selected, 1);
        }
        return;
    }
    if (state.page == Page::Upscaling) {
        if (const int gfx_row = GraphicsRowAt(state.selected); gfx_row >= 0) {
            ActivateGraphics(gfx_row, 0);
        } else if (state.selected == PictureEntryRow()) {
            SetState({Page::Picture, 0});
        } else if (const UpscalingItem item = UpscalingItemAt(state.selected); item == UpItemBack) {
            SetState({Page::Main, ItemUpscaling});
        } else {
            StepUpscaling(item, 1);
        }
        return;
    }
    if (state.page == Page::Cheats) {
        const auto cheats = Loader::GamePatch::ListCheats();
        if (state.selected < static_cast<int>(cheats.size())) {
            const auto result = Loader::GamePatch::ToggleCheat(static_cast<size_t>(state.selected));
            SetCheatMessage(result.message);
        } else {
            SetState({Page::Main, ItemCheats});
        }
        return;
    }
	if (state.page == Page::ConfirmRestart) {
		// The same way out as Exit game (the window loop ends, Kyty exits through its normal path), with the
		// wrapper's restart status; no exit marker, so no exit video.
		if (state.selected == ConfirmExitGame) {
			SetState({});
			MarkUserRestart();
			LeaveGame();
		} else {
			SetState({Page::Main, ItemRestart});
		}
		return;
	}
	if (state.selected == ConfirmExitGame) {
		SetState({});
        MarkUserExit();
        LeaveGame();
	} else {
		SetState({Page::Main, ItemExit});
	}
}

void Back(const MenuState& state) {
    if (state.page == Page::Picture) {
        SetState({Page::Upscaling, PictureEntryRow()});
        return;
    }
    if (state.page == Page::Upscaling) {
        SetState({Page::Main, ItemUpscaling});
        return;
    }
    if (state.page == Page::Controllers) {
        SetState({Page::Main, ItemControllers});
        return;
    }
    if (state.page == Page::Pad) {
        const PadRows rows = ReadPadRows();
        int           at   = 0;
        for (int i = 0; i < rows.n; i++) {
            if (rows.pads[static_cast<size_t>(i)].id == state.pad) {
                at = i;
            }
        }
        SetState({Page::Controllers, at});
        return;
    }
    if (state.page == Page::PadMapping) {
        const auto rows = PadPageRows(state.pad);
        const auto it   = std::find(rows.begin(), rows.end(), PadRow::Mapping);
        SetState({Page::Pad, it != rows.end() ? static_cast<int>(it - rows.begin()) : 0, state.pad, state.all_games});
        return;
    }
    if (state.page == Page::Cheats) {
        SetState({Page::Main, ItemCheats});
    } else if (state.page == Page::ConfirmRestart) {
        SetState({Page::Main, ItemRestart});
    } else {
	    SetState(state.page == Page::ConfirmExit ? MenuState {Page::Main, ItemExit} : MenuState {});
    }
}

// Navigation shared by the gamepad and the keyboard. True when the menu took the input.
bool Navigate(int up_down, int left_right, bool accept, bool back) {
	MenuState state = GetState();
	if (state.page == Page::Closed) {
		return false;
	}
	if (up_down != 0) {
		const int count = ItemCount(state);
		state.selected  = (state.selected + up_down + count) % count;
		if (state.page == Page::Main && state.selected == ItemRestart && RestartExitCode() == 0) {
			state.selected = (state.selected + up_down + count) % count; // hidden: no wrapper restart
		}
		SetState(state);
	} else if (left_right != 0 && state.page == Page::Main && state.selected == ItemMonitoring) {
		StepMonitoring(left_right);
	} else if (left_right != 0 && state.page == Page::Upscaling) {
		if (const int gfx_row = GraphicsRowAt(state.selected); gfx_row >= 0) {
			ActivateGraphics(gfx_row, left_right);
		} else {
			StepUpscaling(UpscalingItemAt(state.selected), left_right);
		}
	} else if (left_right != 0 && state.page == Page::Picture) {
		StepPicture(state.selected, left_right);
	} else if (left_right != 0 && state.page == Page::Controllers) {
		ActivateControllers(state.selected, left_right);
	} else if (left_right != 0 && state.page == Page::Pad) {
		const auto rows = PadPageRows(state.pad);
		if (state.selected < static_cast<int>(rows.size())) {
			StepPadRow(state, rows[static_cast<size_t>(state.selected)], left_right);
		}
	} else if (left_right != 0 && state.page == Page::PadMapping) {
		const auto rows = MappingRows(state.pad);
		if (state.selected < static_cast<int>(rows.size()) && rows[static_cast<size_t>(state.selected)] != kResetRow) {
			StepMappingRow(state, rows[static_cast<size_t>(state.selected)], left_right);
		}
	} else if (accept) {
		Activate(state);
	} else if (back) {
		Back(state);
	}
	return true;
}

} // namespace

bool ProcessGameMenuInput(const SDL_Event& event) {
	if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
		const bool down   = event.gbutton.down;
		const auto button = static_cast<SDL_GamepadButton>(event.gbutton.button);
		if (button == SDL_GAMEPAD_BUTTON_BACK) {
			g_back_down = down;
		} else if (button == SDL_GAMEPAD_BUTTON_START) {
			g_start_down = down;
		}
		if (!down) {
			return false; // releases go on to the game: nothing stays held there
		}
		const bool combination = (button == SDL_GAMEPAD_BUTTON_BACK && g_start_down) ||
		                         (button == SDL_GAMEPAD_BUTTON_START && g_back_down);
		if (button == SDL_GAMEPAD_BUTTON_GUIDE || combination) {
			SetState(GameMenuOpen() ? MenuState {} : MenuState {Page::Main, ItemResume});
			return true;
		}
		switch (button) {
			case SDL_GAMEPAD_BUTTON_DPAD_UP: return Navigate(-1, 0, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Navigate(1, 0, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Navigate(0, -1, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Navigate(0, 1, false, false);
			case SDL_GAMEPAD_BUTTON_SOUTH: return Navigate(0, 0, true, false);
			case SDL_GAMEPAD_BUTTON_EAST: return Navigate(0, 0, false, true);
			default: return GameMenuOpen();
		}
	}
	if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
		return GameMenuOpen();
	}
	// A key the menu took on its way down is the menu's on its way up too: the game must not see a lone release
	// (Yotei opened its own pause menu from the Enter/arrow releases of a menu session).
	static std::array<bool, SDL_SCANCODE_COUNT> taken {};
	if (event.type == SDL_EVENT_KEY_UP && event.key.scancode < SDL_SCANCODE_COUNT && taken[event.key.scancode]) {
		taken[event.key.scancode] = false;
		return true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode < SDL_SCANCODE_COUNT &&
	    (event.key.key == SDLK_F10 || GameMenuOpen())) {
		taken[event.key.scancode] = true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F10) {
		if (!event.key.repeat) {
			SetState(GameMenuOpen() ? MenuState {} : MenuState {Page::Main, ItemResume});
		}
		return true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && GameMenuOpen()) {
		switch (event.key.key) {
			case SDLK_UP: return Navigate(-1, 0, false, false);
			case SDLK_DOWN: return Navigate(1, 0, false, false);
			case SDLK_LEFT: return Navigate(0, -1, false, false);
			case SDLK_RIGHT: return Navigate(0, 1, false, false);
			case SDLK_RETURN:
			case SDLK_KP_ENTER: return Navigate(0, 0, true, false);
			case SDLK_ESCAPE:
			case SDLK_BACKSPACE: return Navigate(0, 0, false, true);
			default: return true;
		}
	}
	return false;
}

bool GameMenuOpen() noexcept {
	return g_open.load(std::memory_order_acquire);
}

uint64_t GameMenuRevision() noexcept {
	return g_revision.load(std::memory_order_acquire) + Libs::Controller::PadRouterRevision() +
	       Profiles::Revision() + Loader::GraphicsSettings::Revision();
}

void DrawGameMenu(vk::Extent2D extent) {
	const MenuState state = GetState();
	if (state.page == Page::Closed) {
		return;
	}
	const ImVec2 display(static_cast<float>(extent.width), static_cast<float>(extent.height));
	const float  scale = std::max(std::min(display.x / 1280.0f, display.y / 720.0f), 0.5f);
	ImGui::GetBackgroundDrawList()->AddRectFilled({0.0f, 0.0f}, display, IM_COL32(0, 0, 0, 170));
	ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    constexpr const char* hint = "Cross / Enter: select    Circle / Esc: back    PS / F10: close";
    ImGui::PushFont(nullptr, 17.0f * scale);
    const float hint_width = ImGui::CalcTextSize(hint).x + 2.0f * 24.0f * scale;
    ImGui::PopFont();
    const bool  graphics_rows = state.page == Page::Upscaling && Loader::GraphicsSettings::Snapshot().active;
    const float base_width    = (graphics_rows ? 640.0f : 460.0f) * scale; // the graphics settings rows carry two values
    ImGui::SetNextWindowSize(
        {std::max(std::min(std::max(base_width, hint_width), display.x - 32.0f), 1.0f), 0.0f},
        ImGuiCond_Always);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24.0f * scale, 22.0f * scale});
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 12.0f * scale});
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * scale);
	ImGui::PushFont(nullptr, 22.0f * scale);
	constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
	                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
	                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
	ImGui::Begin("##KytyGameMenu", nullptr, flags);
	ImGui::TextUnformatted("KytyPS5-Native");
	ImGui::SameLine();
	ImGui::TextDisabled("%s", NativeGpu::PrimaryRendering() ? "native PS5 GPU path" : "Vulkan path");
	ImGui::Separator();
	float       row_height = 44.0f * scale; // the patch list uses smaller rows
	bool        follow_selected = false;    // in a scrolled region (the Upscaling page with graphics settings)
	// A label longer than the room left of its value is cut and ends in "...".
	const auto fit = [](const char* text, float room) {
		std::string s(text);
		if (ImGui::CalcTextSize(s.c_str()).x <= room) {
			return s;
		}
		while (!s.empty() && ImGui::CalcTextSize((s + "...").c_str()).x > room) {
			s.pop_back();
			while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u) {
				s.pop_back(); // no half UTF-8 character
			}
		}
		return s + "...";
	};
	// `detail`: a second, smaller line under the label (the Controllers page); the row grows for it.
	auto row = [&](int index, const char* label, const char* value, const char* detail = nullptr) {
        const bool   selected = state.selected == index;
        const ImVec2 start    = ImGui::GetCursorScreenPos();
        const float  width    = ImGui::GetContentRegionAvail().x;
        const float  pad      = 12.0f * scale;
        const float  detail_size = 16.0f * scale;
        const float  height   = detail != nullptr ? row_height + detail_size : row_height;
        auto*        draw     = ImGui::GetWindowDrawList();
        if (selected) {
            draw->AddRectFilled(start, {start.x + width, start.y + height}, IM_COL32(255, 255, 255, 40), 6.0f * scale);
            if (follow_selected) {
                ImGui::SetScrollHereY(0.5f); // keeps the selected row in view
            }
        }
        const float value_width = value != nullptr ? ImGui::CalcTextSize(value).x : 0.0f;
        const float room        = width - value_width - (value != nullptr ? 3.0f : 2.0f) * pad;
        const float line        = ImGui::GetTextLineHeight();
        const float label_y     = start.y + (height - line - (detail != nullptr ? detail_size : 0.0f)) * 0.5f;
        draw->AddText({start.x + pad, label_y}, IM_COL32(240, 240, 245, 255), fit(label, room).c_str());
        if (detail != nullptr) {
            draw->AddText(ImGui::GetFont(), detail_size, {start.x + pad, label_y + line}, IM_COL32(150, 150, 160, 255),
                          detail);
        }
        if (value != nullptr) {
            draw->AddText({start.x + width - value_width - pad, start.y + (height - line) * 0.5f},
                          IM_COL32(170, 200, 255, 255), value);
        }
        ImGui::Dummy({width, height});
	};
	if (state.page == Page::Main) {
		row(ItemResume, "Resume", nullptr);
		row(ItemMonitoring, "Monitoring", MonitoringLabel(PerformanceOverlayMode()));
		{
			const auto gfx = Loader::GraphicsSettings::Snapshot(); // only titles that have graphics settings
			row(ItemUpscaling, "Graphics",
			    gfx.active && gfx.any_pending_restart ? "restart pending"
			    : NativeUpscaler::TitleSupported()    ? NativeUpscaler::UpscalerName(NativeUpscaler::CurrentSettings().upscaler)
			    : UpscalingItems().size() > 1         ? "Resolution"
			                                          : nullptr);
		}
        row(ItemCheats, "Cheats / Patches", nullptr);
		{
			char pads[32];
			std::snprintf(pads, sizeof(pads), "%d connected", Libs::Controller::PadList(nullptr, 0));
			row(ItemControllers, "Controllers", pads);
		}
		if (RestartExitCode() != 0) {
			row(ItemRestart, "Restart game", nullptr);
		}
		row(ItemExit, "Exit game", nullptr);
    } else if (state.page == Page::Picture) {
		using PostFx::Value;
		ImGui::TextUnformatted(kPictureName);
		row_height = 36.0f * scale; // ten rows
		row(PicSharpen, "Sharpening (CAS)", PictureLabel(Value::Sharpen).c_str());
		row(PicDeband, "Debanding", PictureLabel(Value::Deband).c_str());
		row(PicSaturation, "Saturation", PictureLabel(Value::Saturation).c_str());
		row(PicVibrance, "Vibrance", PictureLabel(Value::Vibrance).c_str());
		row(PicContrast, "Contrast", PictureLabel(Value::Contrast).c_str());
		row(PicGamma, "Gamma", PictureLabel(Value::Gamma).c_str());
		row(PicBrightness, "Brightness", PictureLabel(Value::Brightness).c_str());
		row(PicLut, "Colour LUT", PictureLabel(Value::LutMix).c_str());
		row(PicReset, "Reset all", nullptr);
		row(PicBack, "Back", nullptr);
		ImGui::Separator();
		ImGui::PushFont(nullptr, 16.0f * scale);
		ImGui::TextWrapped("Applied to the game's frame on its way to the screen (not to this menu), at once; kept for this game's "
		                   "next start.");
		const std::string& lut = PostFx::LutPath();
		if (lut.empty()) {
			ImGui::TextWrapped("Colour LUT: a .cube file at ~/.config/KytyPS5-Native/lut/<title id>.cube is read when the game starts.");
		} else {
			ImGui::TextWrapped("Colour LUT: %s", lut.c_str());
		}
		ImGui::PopFont();
    } else if (state.page == Page::Upscaling) {
        using namespace NativeUpscaler;
        namespace Gfx    = Loader::GraphicsSettings;
        const auto gfx   = Gfx::Snapshot();
        const auto items = UpscalingItems();
        const auto at    = [&](UpscalingItem it) {
            return static_cast<int>(std::find(items.begin(), items.end(), it) - items.begin());
        };
        // The upscaling rows, the Picture entry, the graphics settings rows, then Back. With graphics settings in a
        // region that scrolls with the selection, the selected setting's notes under it.
        const int pic_row    = static_cast<int>(items.size()) - 1;
        const int gfx_first  = pic_row + 1;
        const int gfx_n      = static_cast<int>(gfx.settings.size());
        const int gfx_rows   = gfx.active ? gfx_n + static_cast<int>(GfxActionCount) : 0;
        const int back_index = gfx_first + gfx_rows;
        const int gfx_sel    = state.selected >= gfx_first && state.selected < back_index ? state.selected - gfx_first : -1;
        ImGui::TextUnformatted("Graphics");
        if (gfx.active) {
            const float region = std::max(display.y * 0.92f - 260.0f * scale, 200.0f * scale); // title, notes, padding
            ImGui::SetNextWindowSizeConstraints({0.0f, 0.0f}, {FLT_MAX, region});
            ImGui::BeginChild("##UpscalingGraphics", {0.0f, 0.0f}, ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize,
                              ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
            follow_selected = true;
        }
        // Render resolution (Game / Scale / Fixed, its value and status), or render and output resolution (next start),
        // then Back and the selected row's note.
        const auto resolution_rows = [&] {
            const NextStart next = NextStartChoice();
            if (at(UpItemRenderMode) < static_cast<int>(items.size())) {
                const RrView      rv   = RrViewNow();
                const RrShown     rs   = RrShownChoice(rv);
                const std::string mode = rv.unavailable ? std::string("Not available for this version")
                                                        : std::string("< ") + RR::KindName(rs.c.kind) + " >";
                row(at(UpItemRenderMode), rv.live ? "Render resolution" : "Render resolution (next start)", mode.c_str());
                if (at(UpItemRenderValue) < static_cast<int>(items.size())) {
                    row(at(UpItemRenderValue), rs.c.kind == RR::Kind::Scale ? "Scale" : "Height", RrValueText(rv, rs).c_str());
                }
                if (const std::string st = RrStatus(rv); !st.empty()) {
                    ImGui::PushFont(nullptr, 16.0f * scale);
                    ImGui::TextWrapped("%s", st.c_str());
                    ImGui::PopFont();
                }
            }
            if (at(UpItemRender) < static_cast<int>(items.size())) {
                const std::string v = "< " + RenderChoiceName(next.preset) + " >";
                row(at(UpItemRender), "Render resolution (next start)", v.c_str());
            }
            if (at(UpItemOutput) < static_cast<int>(items.size())) {
                const std::string v = "< " + OutputChoiceName(next.output) + " >";
                row(at(UpItemOutput), "Output (next start)", v.c_str()); // (the longer label was cut by its value)
            }
            if (at(UpItemHlxBackend) < static_cast<int>(items.size())) {
                row(at(UpItemHlxBackend), "HLX DLSS backend (next start)",
                    HlxBackendNext() == "vulkan" ? "< Vulkan >" : "< D3D12 (default, faster) >");
            }
            row(pic_row, kPictureName, PostFx::Active() ? "On" : "Off");
            if (gfx_rows == 0) {
                row(back_index, "Back", nullptr); // with graphics settings: after them
            }
            const UpscalingItem selected_item = state.selected >= pic_row ? UpItemBack : UpscalingItemAt(state.selected);
            std::string         note          = UpscalingNote(selected_item);
            // A row marked (next start): Restart game (Main page) is the way to it now. Text only.
            const bool next_start = selected_item == UpItemRender || selected_item == UpItemOutput ||
                                    selected_item == UpItemHlxBackend ||
                                    ((selected_item == UpItemRenderMode || selected_item == UpItemRenderValue) &&
                                     at(UpItemRenderMode) < static_cast<int>(items.size()) && !RrViewNow().live);
            if (next_start && RestartExitCode() != 0) { // (Restart game is a Main page row)
                note += note.empty() || note.back() == ' ' ? "To apply it now: Main page, Restart game." : " To apply it now: Main page, Restart game.";
            }
            if (!note.empty()) {
                ImGui::PushFont(nullptr, 16.0f * scale);
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("%s", note.c_str());
                ImGui::PopStyleColor();
                ImGui::PopFont();
            }
        };
        if (!TitleSupported()) {
            ImGui::PushFont(nullptr, 16.0f * scale);
            ImGui::TextWrapped("%s", Status().c_str());
            ImGui::PopFont();
            resolution_rows();
            if (items.size() > 1) {
                ImGui::PushFont(nullptr, 16.0f * scale);
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("Left / Right: render and output resolution for the next start (the game's own is the PS5's). "
                                   "Below it the picture is softer than on a PS5.");
                ImGui::PopStyleColor();
                ImGui::PopFont();
            }
        } else {
            const auto s      = CurrentSettings();
            const int  level  = s.preset == Preset::Custom ? s.level : PresetLevel(s.preset);
            const auto size   = LevelSize(level);
            const auto output = OutputSize();
            const auto target = TargetSize();
            char       ratio[160];
            const std::string up = std::string("< ") + UpscalerName(s.upscaler) + " >";
            row(UpItemUpscaler, "Upscaler", up.c_str());
            char sharp[64];
            if (s.sharpness < 0) {
                std::snprintf(sharp, sizeof(sharp), "< The game's >");
            } else if (s.sharpness == 0) {
                std::snprintf(sharp, sizeof(sharp), "< Off >");
            } else {
                std::snprintf(sharp, sizeof(sharp), "< %d.%d >", s.sharpness / 10, s.sharpness % 10);
            }
            row(UpItemSharpness, "FSR 3.1 sharpening", sharp);
            const std::string fg = std::string("< ") + FrameGenName(FrameGen()) + " >";
            row(UpItemFrameGen, "Frame generation", fg.c_str());
            const int         flip  = VideoOut::VideoOutFlipRateOverride();
            const int         own   = VideoOut::VideoOutTitleFlipRate();
            const std::string flips = flip < 0   ? std::string("< The game's own") +
                                                     (own == 0   ? " (every vblank) >" :
                                                      own == 1   ? " (every 2nd vblank) >" :
                                                      own == 2   ? " (every 3rd vblank) >" : " >") :
                                      flip == 0 ? std::string("< Off (every vblank) >") :
                                      flip == 1 ? std::string("< On (every 2nd vblank) >") :
                                                  std::string("< On (every 3rd vblank) >");
            row(UpItemFlipRate, "Flip rate cap", flips.c_str());
            resolution_rows();
            ImGui::Separator();
            ImGui::PushFont(nullptr, 16.0f * scale);
            // What runs now, in one line: the upscaler with its input and output (Status), and the screen when the game
            // scales its output further (GTA VI's TAA outputs at the render size; the game's own pass fills the 4K
            // screen). The preset's sizes only when HLX or FSR 3.1 runs with a fixed preset: with the game's own
            // resolution the Status line already says it all (the old "Dynamic (game): resolution chosen by the game"
            // line named a preset that was not in use with TAA).
            std::string now = Status();
            if (output.second != 0 && output.second != extent.height && now.find(" -> ") != std::string::npos) {
                now += ", shown at " + std::to_string(extent.width) + "x" + std::to_string(extent.height);
            }
            ImGui::TextWrapped("%s", now.c_str());
            if (s.upscaler != UpscalerKind::Game && level >= 0 && size.first != 0) {
                const auto to = target.first != 0 ? target : output;
                std::snprintf(ratio, sizeof(ratio), "Render preset %s: %u x %u -> %u x %u (%.2fx)", PresetName(s.preset), size.first,
                              size.second, to.first, to.second, static_cast<double>(to.first) / size.first);
                ImGui::TextUnformatted(ratio);
            }
            if (const std::string fg_status = FrameGenStatus(); !fg_status.empty()) {
                ImGui::TextWrapped("%s", fg_status.c_str());
            } else if (FrameGen() == FrameGenMode::Fsr3) {
                ImGui::TextWrapped("Frame generation: one interpolated frame between real frames (FSR 3.1); the game runs at half the refresh rate.");
            } else if (FrameGen() == FrameGenMode::Fsr3Dynamic) {
                ImGui::TextWrapped("Frame generation: interpolated frames (FSR 3.1) only for the refreshes the game misses; none at 60 FPS.");
            }
            if (level > 15) {
                ImGui::TextWrapped("Below 1920 x 1080 (the game's lowest built-in level) is experimental.");
            }
            if (s.output_h != 0 && s.upscaler == UpscalerKind::Game) {
                ImGui::TextWrapped("Output %dp applies to HLX; the game's own upscaler outputs at the game's resolution.", s.output_h);
            } else if (s.output_h != 0 && level < 0) {
                ImGui::TextWrapped("Output %dp needs a fixed preset; with the game's dynamic resolution HLX outputs at the game's resolution.",
                                   s.output_h);
            }
            // Amber, only when it applies: a render size that waits for a restart, and the memory warning while the
            // upscaler or frame generation row is selected (it ran off the bottom of the page when always shown).
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.28f, 1.0f)); // amber
            const std::string next_preset = NextStartChoice().preset;
            // (GTA VI with the live scale: the Render resolution rows set the size now, with every upscaler)
            if (const int restart = RrWhich() == RrBackend::Gta ? 0 : RenderSizeRestart(); restart == 1) {
                ImGui::TextWrapped("This start began with HLX's %s render size; the game's own size comes back at the next start "
                                   "(Main page: Restart game).",
                                   PresetName(s.preset));
            } else if (restart == 2 && !next_preset.empty() && next_preset != "dynamic") {
                // (the next start's preset: "" and "dynamic" are the game's own size, which this start already has)
                ImGui::TextWrapped("The %s render size applies from the next start (Main page: Restart game); this start began "
                                   "with the game's own upscaler and size.",
                                   RenderChoiceName(next_preset).c_str());
            }
            const UpscalingItem sel = state.selected >= pic_row ? UpItemBack : UpscalingItemAt(state.selected); // (as selected_item)
            if (sel == UpItemUpscaler || sel == UpItemFrameGen) {
                ImGui::TextWrapped("Switching during play restarts the upscaler; with frame generation and little free memory that "
                                   "can take the BC-250 down. Safer: choose before the game starts.");
            }
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        if (gfx.active) {
            // The title's graphics settings: a setting's row shows the chosen value; its second line the game's own
            // value and what is in memory now.
            ImGui::Separator();
            ImGui::TextUnformatted(("Graphics settings: " + gfx.game_name).c_str());
            row_height = 30.0f * scale;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 4.0f * scale});
            ImGui::PushFont(nullptr, 19.0f * scale);
            static constexpr const char* kActions[GfxActionCount] = {"Apply (live settings now)", "Save to the settings file",
                                                                     "Give all back to the game"};
            for (int index = 0; index < gfx_rows; ++index) {
                if (index >= gfx_n) {
                    row(gfx_first + index, kActions[index - gfx_n], nullptr);
                    continue;
                }
                const auto& v = gfx.settings[static_cast<size_t>(index)];
                std::string value = "< " + v.formatted_staged + " >";
                if (v.pending_restart) value += "  restart";
                if (v.overwritten_by_game) value += "  game changed";
                char line[192];
                std::snprintf(line, sizeof(line), "%s%s  |  game's own: %s  |  now: %s",
                              v.apply_mode == Gfx::ApplyMode::Live ? "live" : "at start",
                              v.staged_has_override != v.has_override ? " (not applied)" : "",
                              v.original_known ? v.formatted_original.c_str() : "?", v.formatted_effective.c_str());
                row(gfx_first + index, v.label.c_str(), value.c_str(), line);
            }
            ImGui::PopFont();
            ImGui::PopStyleVar();
            row_height = 44.0f * scale;
            row(back_index, "Back", nullptr);
            ImGui::EndChild();
            follow_selected = false;
            if (gfx_sel >= 0) {
                ImGui::Separator();
                ImGui::PushFont(nullptr, 16.0f * scale);
                if (!gfx.last_action_message.empty()) {
                    ImGui::TextWrapped("%s", gfx.last_action_message.c_str());
                }
                if (gfx_sel < gfx_n) {
                    ImGui::TextWrapped("%s", gfx.settings[static_cast<size_t>(gfx_sel)].description.c_str());
                }
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("Left / Right: choose. Live settings take effect with Apply; 'at start' ones after Save and a "
                                   "restart. Nothing is saved until Save.");
                ImGui::PopStyleColor();
                ImGui::PopFont();
            }
        }
    } else if (state.page == Page::Cheats) {
        ImGui::TextUnformatted("Cheats / Patches");
        const auto cheats = Loader::GamePatch::ListCheats();
        if (cheats.empty())
            ImGui::TextDisabled("%s", Loader::GamePatch::CheatStatus().c_str());
        // A patch file can hold more patches than fit on the screen (28 in one we use): only the rows that fit are
        // drawn, the window follows the selection, and a bar on the right shows where it is in the list.
        const int   total   = static_cast<int>(cheats.size()) + 1; // the patches and Back
        row_height          = 34.0f * scale;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 4.0f * scale});
        ImGui::PushFont(nullptr, 19.0f * scale);
        const float spacing = 4.0f * scale;
        const float fixed   = 290.0f * scale;                       // title, header, hint lines, the note, padding
        const int   fit     = std::max(3, static_cast<int>((display.y * 0.92f - fixed) / (row_height + spacing)));
        const int   shown   = std::min(total, fit);
        static int  first   = 0;
        if (state.selected < first) first = state.selected;
        if (state.selected >= first + shown) first = state.selected - shown + 1;
        first = std::clamp(first, 0, total - shown);
        ImGui::PushFont(nullptr, 16.0f * scale);
        if (first > 0)
            ImGui::TextDisabled("^ %d more above", first);
        ImGui::PopFont();
        const float list_top = ImGui::GetCursorScreenPos().y;
        for (int index = first; index < first + shown; ++index) {
            if (index == total - 1) {
                row(index, "Back", nullptr);
                continue;
            }
            const auto& c = cheats[static_cast<size_t>(index)];
            // Applied is what is running; enabled is saved for the next launch.
            std::string value;
            if (c.applied != c.enabled) {
                value = c.enabled ? "ON (next)" : "OFF (next)";
            } else if (c.live) {
                value = c.enabled ? "ON  LIVE" : "OFF LIVE";
            } else {
                value = c.applied ? "ON  ACTIVE" : "OFF";
            }
            row(index, c.name.c_str(), value.c_str());
        }
        const float list_bottom = ImGui::GetCursorScreenPos().y - spacing;
        if (shown < total) {
            // the scroll bar, in the window's right padding
            const float x     = ImGui::GetWindowPos().x + ImGui::GetWindowSize().x - 12.0f * scale;
            const float track = list_bottom - list_top;
            const float thumb = std::max(track * static_cast<float>(shown) / static_cast<float>(total), 12.0f * scale);
            const float y     = list_top + (track - thumb) * static_cast<float>(first) / static_cast<float>(total - shown);
            auto*       draw  = ImGui::GetWindowDrawList();
            draw->AddRectFilled({x - 2.0f * scale, list_top}, {x + 2.0f * scale, list_bottom}, IM_COL32(255, 255, 255, 30),
                                2.0f * scale);
            draw->AddRectFilled({x - 3.0f * scale, y}, {x + 3.0f * scale, y + thumb}, IM_COL32(170, 200, 255, 200), 3.0f * scale);
        }
        ImGui::PushFont(nullptr, 16.0f * scale);
        if (first + shown < total)
            ImGui::TextDisabled("v %d more below", total - first - shown);
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::PopStyleVar();
        ImGui::Separator();
        ImGui::PushFont(nullptr, 16.0f * scale);
        const auto message = CheatMessage();
        if (!message.empty())
            ImGui::TextWrapped("%s", message.c_str());
        else
            ImGui::TextWrapped("LIVE: safe one-byte patch only. Code hooks require game restart.");
        ImGui::PopFont();
	} else if (state.page == Page::Controllers) {
		ImGui::TextUnformatted("Controllers");
		const PadRows rows     = ReadPadRows();
		const int     keyboard = Libs::Controller::KeyboardPlayerSetting();
		for (int i = 0; i < rows.n; i++) {
			const auto& e = rows.pads[static_cast<size_t>(i)];
			char        detail[32];
			char        value[24];
			if (e.battery >= 0) {
				std::snprintf(detail, sizeof(detail), "%s, %d%%", e.wireless ? "Wireless" : "USB", e.battery);
			} else {
				std::snprintf(detail, sizeof(detail), "%s", e.wireless ? "Wireless" : "USB");
			}
			if (e.player >= 0) {
				std::snprintf(value, sizeof(value), "< Player %d >", e.player + 1);
			} else {
				std::snprintf(value, sizeof(value), "< None >");
			}
			row(i, e.name, value, detail);
		}
		char kb[48];
		if (keyboard == 0) {
			std::snprintf(kb, sizeof(kb), "< Shared with player 1 >");
		} else {
			std::snprintf(kb, sizeof(kb), "< Player %d >", keyboard);
		}
		row(rows.Keyboard(), "Keyboard", kb);
		row(rows.Back(), "Back", nullptr);
	} else if (state.page == Page::Pad) {
		const PadRows rows = ReadPadRows();
		const auto*   e    = FindPad(rows, state.pad);
		ImGui::TextUnformatted(e != nullptr ? e->name : "Controller");
		const auto kind = Profiles::PadKind(state.pad);
		ImGui::PushFont(nullptr, 16.0f * scale);
		if (e == nullptr) {
			ImGui::TextDisabled("Disconnected.");
		} else if (!kind.empty()) {
			ImGui::TextDisabled("Strength and mapping apply to all %s and are kept.", Profiles::KindLabel(kind).c_str());
		}
		const bool title = !state.all_games && !Profiles::Title().empty();
		ImGui::PopFont();
		const auto page_rows = PadPageRows(state.pad);
		const auto strength  = [&](PadRow r, Libs::Controller::Setting setting) {
            // As on the mapping page: this scope's own line, else (this game) the line for every game, else Default.
            const int   own     = Profiles::StrengthPercentIn(state.pad, StrengthOf(r), title);
            const int   every   = title ? Profiles::StrengthPercentIn(state.pad, StrengthOf(r), false) : -1;
            const int   percent = own >= 0 ? own : every;
            const char* from    = own < 0 && every >= 0 ? "All games: " : "";
            // A Steam Controller's haptics line is shown doubled (padProfiles.h kSteamVibrationShown); its Default,
            // half the global setting, then shows as the global setting's percent like the other kinds' Default.
            const int   shown   = r == PadRow::Vibration && kind == "steam" ? Profiles::kSteamVibrationShown : 1;
            char        text[64];
            if (percent < 0) {
                std::snprintf(text, sizeof(text), "< Default (%d%%) >",
                              r == PadRow::Click
                                  ? 100
                                  : static_cast<int>(std::lround(Libs::Controller::GetSettingScale(setting) * 100.0f)));
            } else if (percent == 0) {
                std::snprintf(text, sizeof(text), "< %sOff >", from);
            } else {
                std::snprintf(text, sizeof(text), "< %s%d%% >", from, percent * shown);
            }
            return std::string(text);
		};
		// A switch's value as on the mapping page: this scope's own line, else (this game) the line for every game.
		const auto switch_value = [&](Profiles::Option option, int& from_all) {
			const int own = Profiles::OptionValueIn(state.pad, option, title);
			const int all = title ? Profiles::OptionValueIn(state.pad, option, false) : -1;
			from_all      = own < 0 && all >= 0;
			return own >= 0 ? own : all;
		};
		for (int i = 0; i < static_cast<int>(page_rows.size()); i++) {
			switch (page_rows[static_cast<size_t>(i)]) {
				case PadRow::Scope: {
					char value[48];
					if (title) {
						std::snprintf(value, sizeof(value), "< This game (%s) >", Profiles::Title().c_str());
					} else {
						std::snprintf(value, sizeof(value), "< All games >");
					}
					row(i, "Applies to", value);
					break;
				}
				case PadRow::Player: {
					char value[24];
					if (e != nullptr && e->player >= 0) {
						std::snprintf(value, sizeof(value), "< Player %d >", e->player + 1);
					} else {
						std::snprintf(value, sizeof(value), "< None >");
					}
					row(i, "Player", value);
					break;
				}
				case PadRow::Vibration:
					row(i, kind == "steam" ? "Haptics strength" : "Vibration strength",
					    strength(PadRow::Vibration, Libs::Controller::Setting::VibrationIntensity).c_str());
					break;
				case PadRow::Triggers:
					row(i, "Adaptive trigger strength",
					    strength(PadRow::Triggers, Libs::Controller::Setting::TriggerEffectIntensity).c_str());
					break;
				case PadRow::GripSpeaker: {
					int        all   = 0;
					const int  value = switch_value(Profiles::Option::GripSpeaker, all);
					const bool on    = Libs::Controller::SteamGrip::SpeakerEnabled(state.pad);
					row(i, "Speaker on grips", value < 0 ? (on ? "< Default (On) >" : "< Default (Off) >")
					                         : value == 1 ? (all ? "< All games: On >" : "< On >")
					                                      : (all ? "< All games: Off >" : "< Off >"));
					break;
				}
				case PadRow::Receiver: {
					int        all   = 0;
					const int  value = switch_value(Profiles::Option::ReceiverMono, all);
					const bool mono  = Libs::Controller::SteamGrip::ReceiverMono(state.pad);
					row(i, "Receiver audio", value < 0 ? (mono ? "< Default (8 kHz mono) >" : "< Default (4 kHz stereo) >")
					                       : value == 1 ? (all ? "< All games: 8 kHz mono >" : "< 8 kHz mono >")
					                                    : (all ? "< All games: 4 kHz stereo >" : "< 4 kHz stereo >"));
					break;
				}
				case PadRow::Speaker:
					row(i, "Speaker volume", strength(PadRow::Speaker, Libs::Controller::Setting::SpeakerVolume).c_str());
					break;
				case PadRow::Click:
					row(i, "Trackpad click feedback",
					    strength(PadRow::Click, Libs::Controller::Setting::VibrationIntensity).c_str());
					break;
				case PadRow::Mapping: row(i, "Button mapping", Profiles::HasMapping(state.pad) ? "Changed  >" : ">"); break;
				case PadRow::Back: row(i, "Back", nullptr); break;
			}
		}
	} else if (state.page == Page::PadMapping) {
		const PadRows rows = ReadPadRows();
		const auto*   e    = FindPad(rows, state.pad);
		ImGui::TextUnformatted("Button mapping");
		ImGui::PushFont(nullptr, 16.0f * scale);
		ImGui::TextDisabled("%s: every %s", e != nullptr ? e->name : "Controller",
		                    Profiles::KindLabel(Profiles::PadKind(state.pad)).c_str());
		ImGui::PopFont();
		const auto  list    = MappingRows(state.pad);
		const bool  title   = !state.all_games;
		const int   total   = static_cast<int>(list.size());
		row_height          = 34.0f * scale;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 4.0f * scale});
		ImGui::PushFont(nullptr, 19.0f * scale);
		const float spacing = 4.0f * scale;
		const float fixed   = 290.0f * scale;
		const int   fit     = std::max(3, static_cast<int>((display.y * 0.92f - fixed) / (row_height + spacing)));
		const int   shown   = std::min(total, fit);
		static int  first   = 0;
		if (state.selected < first) first = state.selected;
		if (state.selected >= first + shown) first = state.selected - shown + 1;
		first = std::clamp(first, 0, total - shown);
		ImGui::PushFont(nullptr, 16.0f * scale);
		if (first > 0)
			ImGui::TextDisabled("^ %d more above", first);
		ImGui::PopFont();
		for (int index = first; index < first + shown; ++index) {
			const int r = list[static_cast<size_t>(index)];
			if (r == kScopeRow) {
				char value[48];
				if (title) {
					std::snprintf(value, sizeof(value), "< This game (%s) >", Profiles::Title().c_str());
				} else {
					std::snprintf(value, sizeof(value), "< All games >");
				}
				row(index, "Applies to", value);
			} else if (r == kResetRow) {
				row(index, title ? "Reset this game's mapping" : "Reset the mapping for all games", nullptr);
			} else if (r == kBackRow) {
				row(index, "Back", nullptr);
			} else {
				const char* source = Profiles::kSources[r].name;
				const auto  own    = Profiles::TargetIn(state.pad, source, title);
				std::string value;
				if (!own.empty()) {
					value = "< " + TargetLabel(own) + " >";
				} else if (const auto shipped = title ? Profiles::ShippedTarget(state.pad, source) : std::string {};
				           !shipped.empty()) {
					value = "< Game default: " + TargetLabel(shipped) + " >";
				} else if (const auto every = title ? Profiles::TargetIn(state.pad, source, false) : std::string {};
				           !every.empty()) {
					value = "< All games: " + TargetLabel(every) + " >";
				} else {
					value = "< Default >";
				}
				row(index, Profiles::kSources[r].label, value.c_str());
			}
		}
		ImGui::PushFont(nullptr, 16.0f * scale);
		if (first + shown < total)
			ImGui::TextDisabled("v %d more below", total - first - shown);
		ImGui::PopFont();
		ImGui::PopFont();
		ImGui::PopStyleVar();
		ImGui::Separator();
		ImGui::PushFont(nullptr, 16.0f * scale);
		ImGui::TextWrapped("Left / Right: change. Default: the input settings' mapping. L2 / R2 at a percentage: a "
		                   "button gives that pull, a trigger is scaled to it. Saved at once.");
		ImGui::PopFont();
	} else if (state.page == Page::ConfirmRestart) {
		ImGui::TextUnformatted("Restart the game?");
		ImGui::TextDisabled("Unsaved progress is lost.");
		ImGui::PushFont(nullptr, 16.0f * scale);
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::TextWrapped("The game closes and starts again with the choices marked (next start).");
		ImGui::PopStyleColor();
		ImGui::PopFont();
		row(ConfirmExitGame, "Restart game", nullptr);
		row(ConfirmCancel, "Cancel", nullptr);
	} else {
		ImGui::TextUnformatted("Exit the game?");
		ImGui::TextDisabled("Progress the game has not saved is lost.");
		row(ConfirmExitGame, "Exit game", nullptr);
		row(ConfirmCancel, "Cancel", nullptr);
	}
	ImGui::Separator();
	ImGui::PushFont(nullptr, 17.0f * scale);
	ImGui::TextDisabled("Cross / Enter: select    Circle / Esc: back    PS / F10: close");
	ImGui::PopFont();
	ImGui::End();
	ImGui::PopFont();
	ImGui::PopStyleVar(3);
}

} // namespace Libs::Graphics
