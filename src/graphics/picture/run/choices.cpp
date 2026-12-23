#include "graphics/picture/run/choices.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>

#include "graphics/native_gpu/imagePipeline.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/run/pssrRoute.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/startPlan.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/presentation/postFx.h"
#include "loader/renderResolution.h"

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

Control::ChangeFacts ChangeFacts() {
	return {.sizing = Sizing(), .written_level = Written().Now(), .best_level = g_table.BestLevel()};
}
} // namespace

Picture::Size LastOutput() { // {0, 0}: not seen yet
	const uint32_t o = g_last_output.load(std::memory_order_relaxed);
	return {o >> 16u, o & 0xffffu};
}

// The Sharpening row to whoever sharpens: a Kyty upscaler does it itself (`sharpness`, in its frame message), else CAS after the game's.
void ApplySharpen() {
	namespace PostFx = Libs::Graphics::PostFx;
	const int          step = PostFx::SharpenStep();
	const UpscalerKind up   = g_choices.Now().upscaler;
	const bool         kyty = up != UpscalerKind::Game;
	g_choices.Change([&](Choices& c) { c.sharpness = kyty ? step : -1; });
	PostFx::SetSharpenStep(step, kyty);
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step, ImagePipeline::SharpenTarget(step, kyty),
	        UpscalerName(up), !kyty && step > 0 ? step * 10 : 0);
}
void ReportDynamicFrameGen() {
	ImagePipeline::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
	                              "this game supports only the dynamic mode");
}

namespace {
// What the menu file and the environment ask for, as far as it goes here. Once a run, by whoever needs it first (EnsureSettings).
void LoadSettings() {
	const auto start = Control::StartWith(g_choices.Now(), g_switches.start,
	                                      {.sizing                = Sizing(),
	                                       .written_level         = Written().Now(),
	                                       .dynamic_framegen_only = Prof().framegen.dynamic_only,
	                                       .full_missing          = HlxFullMissing});
	g_choices.Change([&](Choices& c) { Control::TakeStart(start, &c); });
	g_automatic.Wait(start, g_switches.start.framegen_when_slow);
	if (start.full_missing) g_full_missing = true;
	if (start.find_best) g_table.FindBest();
	if (start.framegen_dynamic) ReportDynamicFrameGen();
	ApplySharpen(); // (before the line below: it has the sharpness in use)
	Control::LogStart(start, g_choices.Now());
}
} // namespace

void EnsureSettings() {
	[[maybe_unused]] static const bool once = (LoadSettings(), true);
}

namespace {
// The controller has shown the best its mode allows: a row that is a share of it takes its level now. The level in use from here on.
int ModeBestFound(const Titles::ResolutionTable::Best& best) {
	const auto now   = g_choices.Now();
	const bool runs  = now.upscaler != UpscalerKind::Game && Upscale::IsUp(g_session.Now());
	auto       facts = ChangeFacts();
	facts.best_level = best.level;
	const auto next  = Control::AtBestLevel(now, runs, facts);
	const int  level = next ? next->level : now.level;
	if (next) {
		g_choices.Change([&](Choices& c) {
			c.level  = next->level;
			c.preset = next->preset;
		});
		g_hlx_reset = true;
	}
	const auto size = Titles::LevelSize(level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        best.lines, best.entry, best.level, best.steady ? 1 : 0, RR::Key(now.Row()).c_str(), level, size.w, size.h, next ? 1 : 0);
	return level;
}
} // namespace

// Game thread, once a frame of the title's own FSR 3, before it picks its render size.
void DrsHook() {
	static Titles::DrsDiagnostics diagnostics(g_switches.drs);
	const TitleProfile&           P = Prof();
	diagnostics.Before(P);
	if (const auto& at = P.render_sizes) {
		g_table.Frame({.sizes = reinterpret_cast<volatile uint32_t*>(at->sizes),
		               .held  = reinterpret_cast<volatile int32_t*>(at->held),
		               .now   = reinterpret_cast<const volatile uint32_t*>(at->now),
		               .entry = reinterpret_cast<const volatile int32_t*>(at->entry)},
		              g_choices.Now().level, LastOutput(), ModeBestFound);
	}
	diagnostics.After(P);
}

// The title was seen rendering at `level`: the size Kyty counts on from now on, until the player asks for another.
void RenderAt(int level) {
	g_choices.Change([level](Choices& c) {
		c.level  = level;
		c.preset = Titles::PresetOfLevel(level, Control::TargetLines(c), Sizing());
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
	return p == Preset::Custom && Sizing().Known() ? now.level : Titles::LevelOfPreset(p, Control::TargetLines(now), Sizing());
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

bool RenderTableMapped() { return TitleSupported() && Prof().render_sizes; }
RenderResolutionInfo RenderResolutionState() {
	const auto           now = g_choices.Now();
	const auto           seen = g_table.Seen();
	const int            best = g_table.BestLevel();
	RenderResolutionInfo i;
	i.kind        = static_cast<int>(now.row);
	i.value       = now.row_value;
	i.mode_best_h = best >= 0 ? RR::LevelHeight(best) : 0;
	i.game_lo_h   = seen.lowest;
	i.game_hi_h   = seen.highest;
	i.now_h       = seen.now;
	i.probing     = g_table.Finding();
	return i;
}
void RenderResolutionSet(int kind, int value, bool now) {
	if (!RenderTableMapped()) return;
	const RR::Choice row {static_cast<RR::Kind>(kind), value};
	const auto       key = RR::Key(row);
	if (!now) {
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"next start\"}", key.c_str());
		return;
	}
	g_choices.Change([&](Choices& c) {
		c.row       = row.kind;
		c.row_value = row.value;
	});
	if (row.kind == RR::Kind::Scale) { // (ModeBestFound applies it)
		g_table.FindBest();
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", key.c_str());
		return;
	}
	const auto s = Control::WithRow(g_choices.Now(), row, ChangeFacts());
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", key.c_str(), s.level);
	ApplySettings(s);
}
void RenderResolutionReprobe() {
	if (RenderTableMapped() && g_choices.Now().row == RR::Kind::Scale) g_table.FindBest();
}

Settings CurrentSettings() {
	return g_choices.Now();
}
int Sharpen() {
	return Libs::Graphics::PostFx::SharpenStep();
}
void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
	ApplySharpen(); // (to the upscaler in use; the game's own on a title without a profile)
}
int Despeckle() {
	return g_choices.Now().despeckle;
}
void SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	g_choices.Change([&](Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}
// Where the game shows HDR, the route before the last pass never takes a frame: the profile knows only the SDR pass.
bool CompositeSdrOnly() {
	return Prof().last_pass && !Prof().last_pass->hdr;
}
bool GameStretches() {
	return Prof().last_pass.has_value();
}
bool FullAskedMissing() {
	return g_full_missing.load();
}
bool FgDynamicOnly() {
	return Prof().framegen.dynamic_only;
}
bool DespeckleApplies(UpscalerKind u) {
	return u != UpscalerKind::Game && Prof().LastPassHasTable(); // (every upscaler but the title's own, on the composite route)
}

void ApplySettings(const Settings& in) {
	if (!TitleSupported()) return;
	g_automatic.UpscalerChosen(); // (by the player, or by the automatic start itself)
	if (!UpscalerAvailable(in.upscaler)) { // (the menu does not offer it then)
		g_refusal.Set(in.upscaler, Control::kNotInTheFiles);
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	const auto now = g_choices.Now();
	if (in.upscaler != UpscalerKind::Game && in.upscaler != now.upscaler && !Upscale::IsUp(g_session.Now())) {
		// (Frame generation gives all it has back for the start, and FSR3's memory goes first; then the start looks again: MakeRoom.)
		const auto level    = Titles::LevelSize(in.level);
		const int  render_h = level.h != 0 ? static_cast<int>(level.h) : Titles::kFullLines;
		const long back     = g_pool.MiB() + g_fg_stage.HeldMiB();
		const int  output_h = level.h != 0 || PssrSession() ? Control::TargetLines(in) : Titles::kFullLines; // (as MakeRoom counts it)
		if (RoomFor(in.upscaler, render_h, output_h, back, "choice") != Memory::Room::Fits) {
			g_refusal.Set(in.upscaler, Control::kNoMemoryNow);
			return;
		}
	}
	const auto to = Control::ChangeTo(now, in, ChangeFacts());
	if (to.other_upscaler) { // (not at a render size's change: that comes here too)
		g_full_missing = false; // (another choice: Full is no longer the one asked)
		g_refusal.Forget();
		g_render_size.EndRefusals();
	}
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(g_session.Now(), to.other_images)) RequestHlxStop();
	};
	stop_old();
	if (to.next.level != now.level) g_hlx_reset = true;
	g_choices.Change([&](Choices& c) {
		c.upscaler = to.next.upscaler;
		c.level    = to.next.level;
		c.output_h = to.next.output_h;
		c.preset   = to.next.preset;
	});
	if (in.upscaler != UpscalerKind::Game && to.other_upscaler) { // (after the choice is stored: a start from here on is the new one's)
		g_session.NewAttempt();
		g_hlx_reset = true; // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != g_choices.Now().sharpness) {
		Libs::Graphics::PostFx::SetSharpenStep(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	}
	ApplySharpen();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), to.next.level, to.next.output_h, g_choices.Now().sharpness);
}

void ClearRefusal() {
	g_refusal.Forget();
	g_full_missing = false;
}

int RenderSizeRestart() {
	if (!Prof().start_sizes) return 0;
	return Titles::RestartForSize(Plan().applied, g_switches.title.player_preset, g_choices.Now().upscaler != UpscalerKind::Game);
}

} // namespace NativeUpscaler
