#include "graphics/picture/run/desk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/presentation/postFx.h"
#include "loader/renderResolution.h"

namespace NativeUpscaler {

namespace {
namespace RR = RenderResolution;
} // namespace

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

void SetFrameGen(FrameGenMode m) {
	namespace MF = Picture::Control::Mako; // (Selected: the device has the semaphore its own program needs)
	if (m != FrameGenMode::Off && (IsMako(m) ? !(MF::Selected() || (MF::LocalSelected() && TitleSupported())) : !TitleSupported())) return;
	if (!(Prof().framegen.dynamic_only && m == FrameGenMode::Fsr3)) Control::ClearFallback("framegen_cadence"); // (runs as asked)
	if (Prof().framegen.dynamic_only && m == FrameGenMode::Fsr3) {
		m = FrameGenMode::Fsr3Dynamic;
		ReportDynamicFrameGen();
	}
	g_automatic.FrameGenChosen(); // (by the player, or by the automatic start itself)
	g_choices.Change([&](Choices& c) { c.framegen = m; });
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\"}", FrameGenName(m));
	g_fg_stage.Choose(FgChoice()); // (after the choice is stored; the rows are told from there)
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

void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
	ApplySharpen(); // (to the upscaler in use; the game's own on a title without a profile)
}

void SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	g_choices.Change([&](Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}

// Frame generation `fg` once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to
// the upscaler). On a thread of its own: it waits.
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames) {
	const auto fps = g_automatic.WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps) return;
	SetFrameGen(fg);
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(fg), *fps);
}
void InputProven() {
	std::thread([] {
		KeepCheckResult();
		const FrameGenMode fg = g_automatic.TakeFrameGen(); // (before the upscaler: a choice of the player's from here on stands)
		if (const auto up = g_automatic.TakeUpscaler()) {
			Settings s = CurrentSettings();
			s.upscaler = *up;
			ApplySettings(s);
			LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
		}
		if (fg == FrameGenMode::Off) return;
		if (g_automatic.FrameGenWhenSlow()) {
			FrameGenWhenSlow(fg, g_check.GoodFrames());
		} else {
			SetFrameGen(fg);
			LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
		}
	}).detach();
}

} // namespace NativeUpscaler
