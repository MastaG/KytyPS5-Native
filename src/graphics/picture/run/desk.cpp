#include "graphics/picture/run/desk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include "graphics/native_gpu/nativeUpscaler.h"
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
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace NativeUpscaler {

namespace {
namespace RR = RenderResolution;
} // namespace

void ApplySettings(const Settings& in) {
	if (!g_choices.Offered()) return;
	g_choices.Automatic().UpscalerChosen(); // (by the player, or by the automatic start itself)
	if (!UpscalerAvailable(in.upscaler)) { // (the menu does not offer it then)
		g_refusal.Set(in.upscaler, Control::kNotInTheFiles);
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	const auto now = g_choices.Now();
	if (in.upscaler != UpscalerKind::Game && in.upscaler != now.upscaler && !Upscale::IsUp(g_upscaler.Session().Now())) {
		// (Frame generation gives all it has back for the start, and FSR3's memory goes first; then the start looks again: MakeRoom.)
		const auto level    = Titles::LevelSize(in.level);
		const int  render_h = level.h != 0 ? static_cast<int>(level.h) : Titles::kFullLines;
		const long back     = g_upscaler.GameMemory().MiB() + g_guides.Stage().HeldMiB();
		const int  output_h = level.h != 0 || g_title.PssrSession() ? Control::TargetLines(in) : Titles::kFullLines; // (as MakeRoom counts it)
		if (g_upscaler.RoomFor(in.upscaler, render_h, output_h, back, "choice") != Memory::Room::Fits) {
			g_refusal.Set(in.upscaler, Control::kNoMemoryNow);
			return;
		}
	}
	const auto to = Control::ChangeTo(now, in, g_choices.Facts());
	if (to.other_upscaler) { // (not at a render size's change: that comes here too)
		g_choices.ForgetFullMissing(); // (another choice: Full is no longer the one asked)
		g_refusal.Forget();
		g_frames.EndRefusals();
	}
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(g_upscaler.Session().Now(), to.other_images)) g_upscaler.AskStop();
	};
	stop_old();
	if (to.next.level != now.level) g_upscaler.BeginHistory();
	g_choices.Change([&](Choices& c) {
		c.upscaler = to.next.upscaler;
		c.level    = to.next.level;
		c.output_h = to.next.output_h;
		c.preset   = to.next.preset;
	});
	if (in.upscaler != UpscalerKind::Game && to.other_upscaler) { // (after the choice is stored: a start from here on is the new one's)
		g_upscaler.Session().NewAttempt();
		g_upscaler.BeginHistory(); // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != g_choices.Now().sharpness) {
		kEmulator.set_sharpen_step(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	}
	g_choices.PassSharpenOn();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), to.next.level, to.next.output_h, g_choices.Now().sharpness);
}

void ClearRefusal() {
	g_refusal.Forget();
	g_choices.ForgetFullMissing();
}

void SetFrameGen(FrameGenMode m) {
	namespace MF = Picture::Control::Mako; // (Selected: the device has the semaphore its own program needs)
	if (m != FrameGenMode::Off && (IsMako(m) ? !(MF::Selected() || (MF::LocalSelected() && g_choices.Offered())) : !g_choices.Offered())) return;
	if (!(g_title.Profile().framegen.dynamic_only && m == FrameGenMode::Fsr3)) Control::ClearFallback("framegen_cadence"); // (runs as asked)
	if (g_title.Profile().framegen.dynamic_only && m == FrameGenMode::Fsr3) {
		m = FrameGenMode::Fsr3Dynamic;
		g_choices.SayOnlyDynamic();
	}
	g_choices.Automatic().FrameGenChosen(); // (by the player, or by the automatic start itself)
	g_choices.Change([&](Choices& c) { c.framegen = m; });
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\"}", FrameGenName(m));
	g_guides.Stage().Choose(g_guides.Chosen()); // (after the choice is stored; the rows are told from there)
}

void RenderResolutionSet(int kind, int value, bool now) {
	if (!g_choices.TableMapped()) return;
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
		g_title.Table().FindBest();
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", key.c_str());
		return;
	}
	const auto s = Control::WithRow(g_choices.Now(), row, g_choices.Facts());
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", key.c_str(), s.level);
	ApplySettings(s);
}
void RenderResolutionReprobe() {
	if (g_choices.TableMapped() && g_choices.Now().row == RR::Kind::Scale) g_title.Table().FindBest();
}

void SetSharpen(int step) {
	kEmulator.set_sharpen_step(step, false);
	g_choices.PassSharpenOn(); // (to the upscaler in use; the game's own on a title without a profile)
}

void SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	g_choices.Change([&](Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}

namespace {
// Frame generation `fg` once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to
// the upscaler). On a thread of its own: it waits.
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames) {
	const auto fps = g_choices.Automatic().WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps) return;
	SetFrameGen(fg);
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(fg), *fps);
}
} // namespace

// KYTY_FRAMEGEN=auto: with the first real frame the count begins that decides whether the game is slow enough for it.
void FirstPacketTaken() {
	if (!g_choices.Automatic().FrameGenWhenSlow()) return;
	if (const auto fg = g_choices.Automatic().TakeFrameGen(); fg != FrameGenMode::Off) std::thread([fg] { FrameGenWhenSlow(fg, g_frames.Packets().Upscaled()); }).detach();
}
void InputProven() {
	const FrameGenMode fg = g_choices.Automatic().TakeFrameGen(); // (before the upscaler: a choice of the player's from here on stands)
	if (const auto up = g_choices.Automatic().TakeUpscaler()) {
		Settings s = g_choices.Now();
		s.upscaler = *up;
		ApplySettings(s);
		LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
	}
	if (fg == FrameGenMode::Off) return;
	if (g_choices.Automatic().FrameGenWhenSlow()) {
		FrameGenWhenSlow(fg, g_title.Check().GoodFrames());
	} else {
		SetFrameGen(fg);
		LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
	}
}

} // namespace NativeUpscaler
