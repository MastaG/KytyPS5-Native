#include "graphics/picture/run/choices.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/startPlan.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/sessionState.h"

namespace NativeUpscaler {

// What Kyty does at the game's upscaler: a diagnostic mode (KYTY_NATIVE_UPSCALER), else what the player's choice needs. FSR 3.1 in this process
// is served as the helper's networks are: Mode::Hlx too.
Mode GetMode() {
	const Mode fixed = g_switches.mode;
	if (fixed != Mode::Off && fixed != Mode::Hlx) return fixed;
	return g_choices.Now().upscaler == UpscalerKind::Game ? Mode::Off : Mode::Hlx;
}

namespace {
// ---- The render size (graphics/picture/titles) and the player's choices (graphics/picture/control) ----------------
namespace RR = RenderResolution;
} // namespace

Control::ChangeFacts ChangeFacts() {
	return {.sizing = g_title.Sizing(), .written_level = g_title.Written().Now(), .best_level = g_title.Table().BestLevel()};
}

Picture::Size LastOutput() { // {0, 0}: not seen yet
	const uint32_t o = g_last_output.load(std::memory_order_relaxed);
	return {o >> 16u, o & 0xffffu};
}

// The Sharpening row to whoever sharpens: a Kyty upscaler does it itself (`sharpness`, in its frame message), else CAS after the game's.
void ApplySharpen() {
	const int          step = kEmulator.sharpen_step();
	const UpscalerKind up   = g_choices.Now().upscaler;
	const bool         kyty = up != UpscalerKind::Game;
	g_choices.Change([&](Choices& c) { c.sharpness = kyty ? step : -1; });
	kEmulator.set_sharpen_step(step, kyty);
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step, Control::SharpenTarget(step, kyty),
	        UpscalerName(up), !kyty && step > 0 ? step * 10 : 0);
}
void ReportDynamicFrameGen() {
	Control::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
	                        "this game supports only the dynamic mode");
}

namespace {
// What the menu file and the environment ask for, as far as it goes here. Once a run, by whoever needs it first (EnsureSettings).
void LoadSettings() {
	const auto start = Control::StartWith(g_choices.Now(), g_switches.start,
	                                      {.sizing                = g_title.Sizing(),
	                                       .written_level         = g_title.Written().Now(),
	                                       .dynamic_framegen_only = g_title.Profile().framegen.dynamic_only,
	                                       .full_missing          = HlxFullMissing});
	g_choices.Change([&](Choices& c) { Control::TakeStart(start, &c); });
	g_automatic.Wait(start, g_switches.start.framegen_when_slow);
	if (start.full_missing) g_full_missing = true;
	if (start.find_best) g_title.Table().FindBest();
	if (start.framegen_dynamic) ReportDynamicFrameGen();
	ApplySharpen(); // (before the line below: it has the sharpness in use)
	Control::LogStart(start, g_choices.Now());
}
} // namespace

void EnsureSettings() {
	[[maybe_unused]] static const bool once = (LoadSettings(), true);
}

// The title was seen rendering at `level`: the size Kyty counts on from now on, until the player asks for another.
void RenderAt(int level) {
	g_choices.Change([level](Choices& c) {
		c.level  = level;
		c.preset = Titles::PresetOfLevel(level, Control::TargetLines(c), g_title.Sizing());
	});
}

bool UpscalerAvailable(UpscalerKind u) {
	return u != UpscalerKind::HlxFull || !HlxFullMissing();
}
bool HlxDlssBuilt() {
	return !Upscale::NetworkMissing(HlxPaths(), Upscale::Network::Dlss); // (looked for at each call: the Decky plugin may build it before a game)
}
int PresetLevel(Preset p) {
	const auto now = g_choices.Now();
	return p == Preset::Custom && g_title.Sizing().Known() ? now.level : Titles::LevelOfPreset(p, Control::TargetLines(now), g_title.Sizing());
}
std::pair<uint32_t, uint32_t> LevelSize(int level) {
	const auto size = Titles::LevelSize(level);
	return {size.w, size.h};
}
std::pair<uint32_t, uint32_t> TargetSize() {
	const auto out  = OutputSize();
	const auto size = Control::TargetSize(g_choices.Now(), {out.first, out.second});
	return {size.w, size.h};
}
std::pair<uint32_t, uint32_t> OutputSize() {
	const auto out = LastOutput();
	return out != Picture::Size {} ? std::pair {out.w, out.h} : std::pair {Titles::kFullOutput.w, Titles::kFullOutput.h};
}

bool RenderTableMapped() { return TitleSupported() && g_title.Profile().render_sizes; }
RenderResolutionInfo RenderResolutionState() {
	const auto           now = g_choices.Now();
	const auto           seen = g_title.Table().Seen();
	const int            best = g_title.Table().BestLevel();
	RenderResolutionInfo i;
	i.kind        = static_cast<int>(now.row);
	i.value       = now.row_value;
	i.mode_best_h = best >= 0 ? RR::LevelHeight(best) : 0;
	i.game_lo_h   = seen.lowest;
	i.game_hi_h   = seen.highest;
	i.now_h       = seen.now;
	i.probing     = g_title.Table().Finding();
	return i;
}

Settings CurrentSettings() {
	return g_choices.Now();
}
int Sharpen() {
	return kEmulator.sharpen_step();
}
int Despeckle() {
	return g_choices.Now().despeckle;
}
// Where the game shows HDR, the route before the last pass never takes a frame: the profile knows only the SDR pass.
bool CompositeSdrOnly() {
	return g_title.Profile().last_pass && !g_title.Profile().last_pass->hdr;
}
bool GameStretches() {
	return g_title.Profile().last_pass.has_value();
}
bool FullAskedMissing() {
	return g_full_missing.load();
}
bool FgDynamicOnly() {
	return g_title.Profile().framegen.dynamic_only;
}
bool DespeckleApplies(UpscalerKind u) {
	return u != UpscalerKind::Game && g_title.Profile().LastPassHasTable(); // (every upscaler but the title's own, on the composite route)
}

int RenderSizeRestart() {
	if (!g_title.Profile().start_sizes) return 0;
	return Titles::RestartForSize(g_title.Plan().applied, g_switches.title.player_preset, g_choices.Now().upscaler != UpscalerKind::Game);
}

bool CompositeRouteWanted() {
	return g_title.SizedAtStart() && g_title.Profile().last_pass && g_choices.Now().level > 0 && GetMode() == Mode::Hlx && !g_title.PssrSession();
}

// A TAA is seen only once the game draws in 3D. Its profile is for this title and version (the run script chose it), so the settings are there from
// the start; nothing is replaced before the pass has been found and checked.
bool TitleSupported() {
	if (g_title.Profile().taa) {
		EnsureSettings();
		return true;
	}
	return g_title.Running() == Picture::Run::Title::Code::Profiled;
}

// Checked once a run (the run script unpacks before the game).
bool HlxFullMissing() {
	static const bool missing = Upscale::NetworkMissing(HlxPaths(), Upscale::Network::Fsr4Full);
	return missing;
}

bool OutputUnused() {
	const auto now = g_choices.Now();
	// (each packet of PSSR brings its render size; an engine that takes the output itself writes at it: loader/renderDrsBounds.h)
	return now.output_h != 0 && now.level < 0 && !g_title.PssrSession() && !kEmulator.writes_own_target();
}

} // namespace NativeUpscaler
