#include "graphics/picture/run/changes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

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
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace Picture::Run {

namespace {
using Control::FrameGenMode;
using Control::UpscalerKind;
} // namespace

Changes::Changes(Title& title, Choices& choices, Guides& guides, Upscaler& upscaler, Frames& frames, const Emulator& emulator)
    : title_(title), choices_(choices), guides_(guides), upscaler_(upscaler), frames_(frames), emulator_(emulator) {}

bool Changes::Available(UpscalerKind upscaler) const {
	return upscaler != UpscalerKind::HlxFull || !choices_.FullFilesMissing();
}

void Changes::Apply(const Control::Settings& in) {
	if (!choices_.Offered()) return;
	choices_.Automatic().UpscalerChosen(); // (by the player, or by the automatic start itself)
	if (!Available(in.upscaler)) { // (the menu does not offer it then)
		refusal_.Set(in.upscaler, Control::kNotInTheFiles);
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	const auto now = choices_.Now();
	if (in.upscaler != UpscalerKind::Game && in.upscaler != now.upscaler && !Upscale::IsUp(upscaler_.Session().Now())) {
		// (Frame generation gives all it has back for the start, and FSR3's memory goes first; then the start looks again: Upscaler::MakeRoom.)
		const auto level    = Titles::LevelSize(in.level);
		const int  render_h = level.h != 0 ? static_cast<int>(level.h) : Titles::kFullLines;
		const long back     = upscaler_.GameMemory().MiB() + guides_.Stage().HeldMiB();
		const int  output_h = level.h != 0 || title_.PssrSession() ? Control::TargetLines(in) : Titles::kFullLines; // (as MakeRoom counts it)
		if (upscaler_.RoomFor(in.upscaler, render_h, output_h, back, "choice") != Memory::Room::Fits) {
			refusal_.Set(in.upscaler, Control::kNoMemoryNow);
			return;
		}
	}
	const auto to = Control::ChangeTo(now, in, choices_.Facts());
	if (to.other_upscaler) { // (not at a render size's change: that comes here too)
		choices_.ForgetFullMissing(); // (another choice: Full is no longer the one asked)
		refusal_.Forget();
		frames_.EndRefusals();
	}
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(upscaler_.Session().Now(), to.other_images)) upscaler_.AskStop();
	};
	stop_old();
	if (to.next.level != now.level) upscaler_.BeginHistory();
	choices_.Change([&](Control::Choices& c) {
		c.upscaler = to.next.upscaler;
		c.level    = to.next.level;
		c.output_h = to.next.output_h;
		c.preset   = to.next.preset;
	});
	if (in.upscaler != UpscalerKind::Game && to.other_upscaler) { // (after the choice is stored: a start from here on is the new one's)
		upscaler_.Session().NewAttempt();
		upscaler_.BeginHistory(); // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != choices_.Now().sharpness) {
		emulator_.set_sharpen_step(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	}
	choices_.PassSharpenOn();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), to.next.level, to.next.output_h, choices_.Now().sharpness);
}

void Changes::ForgetRefusal() {
	refusal_.Forget();
	choices_.ForgetFullMissing();
}

void Changes::SetFrameGen(FrameGenMode mode) {
	namespace MF = Control::Mako; // (Selected: the device has the semaphore its own program needs)
	if (mode != FrameGenMode::Off && !(IsMako(mode) ? MF::Selected() || (MF::LocalSelected() && choices_.Offered()) : choices_.Offered())) return;
	if (title_.Profile().framegen.dynamic_only && mode == FrameGenMode::Fsr3) {
		mode = FrameGenMode::Fsr3Dynamic;
		Choices::SayOnlyDynamic();
	} else {
		Control::ClearFallback("framegen_cadence"); // (runs as asked)
	}
	choices_.Automatic().FrameGenChosen(); // (by the player, or by the automatic start itself)
	choices_.Change([&](Control::Choices& c) { c.framegen = mode; });
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\"}", FrameGenName(mode));
	guides_.Stage().Choose(guides_.Chosen()); // (after the choice is stored; the rows are told from there)
}

void Changes::SetRenderSize(const RenderResolution::Choice& row, bool now) {
	if (!choices_.TableMapped()) return;
	const auto key = RenderResolution::Key(row);
	if (!now) {
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"next start\"}", key.c_str());
		return;
	}
	choices_.Change([&](Control::Choices& c) {
		c.row       = row.kind;
		c.row_value = row.value;
	});
	if (row.kind == RenderResolution::Kind::Scale) { // (Frames::BestSizeFound applies it)
		title_.Table().FindBest();
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", key.c_str());
		return;
	}
	const auto s = Control::WithRow(choices_.Now(), row, choices_.Facts());
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", key.c_str(), s.level);
	Apply(s);
}
void Changes::FindBestAgain() {
	if (choices_.TableMapped() && choices_.Now().row == RenderResolution::Kind::Scale) title_.Table().FindBest();
}

void Changes::SetSharpen(int step) {
	emulator_.set_sharpen_step(step, false);
	choices_.PassSharpenOn(); // (to the upscaler in use; the game's own on a title without a profile)
}

void Changes::SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	choices_.Change([&](Control::Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}

// Once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to the upscaler). On a thread of its
// own: it waits.
void Changes::SetFrameGenWhenSlow(FrameGenMode mode, const std::atomic<int>& frames) {
	const auto fps = choices_.Automatic().WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps) return;
	SetFrameGen(mode);
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(mode), *fps);
}

// KYTY_FRAMEGEN=auto: with the first real frame the count begins that decides whether the game is slow enough for it.
void Changes::FirstPacketTaken() {
	if (!choices_.Automatic().FrameGenWhenSlow()) return;
	if (const auto fg = choices_.Automatic().TakeFrameGen(); fg != FrameGenMode::Off) std::thread([this, fg] { SetFrameGenWhenSlow(fg, frames_.Packets().Upscaled()); }).detach();
}
void Changes::InputProven() {
	const FrameGenMode fg = choices_.Automatic().TakeFrameGen(); // (before the upscaler: a choice of the player's from here on stands)
	if (const auto up = choices_.Automatic().TakeUpscaler()) {
		Control::Settings s = choices_.Now();
		s.upscaler          = *up;
		Apply(s);
		LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
	}
	if (fg == FrameGenMode::Off) return;
	if (choices_.Automatic().FrameGenWhenSlow()) {
		SetFrameGenWhenSlow(fg, title_.Check().GoodFrames());
	} else {
		SetFrameGen(fg);
		LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
	}
}

} // namespace Picture::Run
