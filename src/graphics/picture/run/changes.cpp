#include "graphics/picture/run/changes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/lsfgSwitches.h"
#include "graphics/picture/control/xefgSwitches.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/upscalers.h"

namespace Picture::Run {

namespace {
using Control::FrameGenMode;
using Control::FrameGenName;
using Control::IsMako;
using Control::UpscalerKey;
using Control::UpscalerKind;
using Control::UpscalerName;
} // namespace

Changes::Changes(Title& title, Choices& choices, Guides& guides, Upscaler& upscaler, Frames& frames, const Emulator& emulator)
    : title_(title), choices_(choices), guides_(guides), upscaler_(upscaler), frames_(frames), emulator_(emulator) {
	if (const auto& start = title.Switches().start; start.refused_why.code != Control::Because::None) refusal_.Set(start.refused, start.refused_why);
}

bool Changes::Available(UpscalerKind upscaler) const {
	return Upscale::Of(upscaler).comes == Upscale::Library::BuiltHere || !choices_.LibraryMissing(upscaler);
}

void Changes::Apply(const Control::Change& asked) {
	std::lock_guard lock(mutex_);
	if (choices_.Picks() && (!asked.upscaler || Available(*asked.upscaler))) return ApplyPicking(asked);
	ApplyNow(asked);
	if (asked.upscaler && choices_.Now().upscaler == *asked.upscaler) { // (it is taken, also where it ran already in the place of one that a switch holds back)
		choices_.ForgetSwitchedOff();
		refusal_.Forget();
	}
}
void Changes::TryAgain() {
	std::lock_guard lock(mutex_);
	choices_.TryAgain();
	if (choices_.Picks()) {
		ApplyPicking({.upscaler = choices_.Chosen()});
	} else if (upscaler_.Session().Now().failed != Upscale::FailedAt::None) {
		frames_.EndRefusals();
		upscaler_.Session().NewAttempt();
		upscaler_.BeginHistory();
	}
}
// The game's own changes (Choices::RenderAt, Frames::BestSizeFound) do not wait for this: what is asked for is decided on the choices as they are when it is
// stored, and what nobody asked for stays as it is then.
//
// Nobody asks for memory here: an upscaler without room for it is chosen all the same, and its start waits (Upscaler::MakeRoom). The one that ran is stopped for it, and
// does not come back though it might fit: the player has asked for another.
void Changes::ApplyNow(const Control::Change& asked) {
	if (!CanChange()) return;
	choices_.Automatic().UpscalerChosen(); // (by the player, or by the automatic start itself)
	const auto seen = choices_.Now();
	const auto in   = asked.Of(seen);
	if (!Available(in.upscaler)) { // (the menu does not offer it then)
		refusal_.Set(in.upscaler, {Control::Because::NotInFiles});
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	auto facts            = choices_.Facts();
	facts.any_render_size = upscaler_.TakesAnyRenderSize();
	const auto decide = [&](const Control::Choices& now) { return Control::ChangeTo(now, asked.Of(now), facts); };
	auto       to     = decide(choices_.Now());
	if (to.other_upscaler) { // (not at a render size's change: that comes here too)
		choices_.ForgetStandIn(); // (another choice: what the start asked for no longer counts)
		refusal_.Forget();
		frames_.EndRefusals();
	}
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes (but any_render_size). Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(upscaler_.Session().Now(), to.other_images)) upscaler_.AskStop();
	};
	stop_old();
	choices_.Change([&](Control::Choices& c) {
		to         = decide(c);
		c.upscaler = to.next.upscaler;
		c.level    = to.next.level;
		c.output_h = to.next.output_h;
		c.preset   = to.next.preset;
	});
	if (to.next.level != seen.level) upscaler_.BeginHistory();
	if (in.upscaler != UpscalerKind::Game && to.other_upscaler) { // (after the choice is stored: a start from here on is the new one's)
		upscaler_.Session().NewAttempt();
		upscaler_.BeginHistory(); // the other network starts its own history
	}
	stop_old();
	choices_.PassSharpenOn();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), to.next.level, to.next.output_h, choices_.Now().sharpness);
}

// ---- Kyty's pick ----
long Changes::NeedOf(UpscalerKind upscaler, const Control::Settings& with) const {
	const auto [render_h, output_h] = choices_.SizesWith(with);
	return upscaler_.NeedMiB(upscaler, render_h, output_h);
}
Control::UpscalerPick::Facts Changes::PickFacts(const Control::Settings& with) const {
	Control::UpscalerPick::Facts facts;
	for (const auto& d: Upscale::kUpscalers) {
		const auto i = static_cast<size_t>(d.kind);
		if (d.kind == UpscalerKind::Game) continue;
		facts.against[i] = choices_.Against(d.kind);
		facts.need[i]    = NeedOf(d.kind, with);
	}
	return facts;
}
UpscalerKind Changes::Pick(const Control::Settings& with) {
	const auto now  = pick_.WaitsForMemory() ? Memory::ReadSystemMemory(true) : Memory::SystemMemory {};
	const long back = upscaler_.HoldsMiB() + guides_.Stage().HeldMiB();
	return pick_.Next(PickFacts(with), choices_.Now().upscaler, now, back);
}
void Changes::PlayerChooses(UpscalerKind upscaler) {
	choices_.PlayerChose(upscaler);
	pick_.Choose(upscaler);
}
bool Changes::TakeStartsChoice() {
	if (choices_.PlayerKnown()) return true;
	choices_.Load();
	if (!choices_.Loaded()) return false;
	PlayerChooses(choices_.Chosen());
	choices_.ForgetStandIn();
	return true;
}
void Changes::TellPick() {
	const auto now  = choices_.Now();
	const auto told = pick_.ToTell(PickFacts(now), now.upscaler);
	{
		std::lock_guard lock(told_mutex_);
		if (told == told_) return;
		told_ = told;
	}
	LogJson("{\"event\":\"upscaler_pick\",\"chosen\":\"%s\",\"asked\":\"%s\",\"runs\":\"%s\",\"why\":\"%s\"}", UpscalerKey(pick_.Chosen()), UpscalerKey(told.asked), UpscalerKey(now.upscaler),
	        Control::Catalog::kFallbackReasons[static_cast<size_t>(told.why.code)].code);
}
Control::UpscalerPick::Told Changes::Told() const {
	std::lock_guard lock(told_mutex_);
	return told_;
}
// The sizes as they were asked for, and with them the upscaler that is to run: one change, so that what runs is stopped once.
void Changes::ApplyPicking(Control::Change asked) {
	if (!TakeStartsChoice() && !asked.upscaler) return ApplyNow(asked); // (Settle picks, once it is known)
	if (asked.upscaler) {
		PlayerChooses(*asked.upscaler);
		choices_.ForgetSwitchedOff();
		refusal_.Forget();
	}
	if (asked.render || asked.output_h) pick_.OtherSize();
	const bool again = asked.upscaler.has_value();
	asked.upscaler   = Pick(asked.Of(choices_.Now()));
	const bool other = asked.upscaler != choices_.Now().upscaler;
	ApplyNow(asked);
	if (again && !other && upscaler_.Session().Now().failed != Upscale::FailedAt::None) { // (he has chosen the one that has failed)
		frames_.EndRefusals();
		upscaler_.Session().NewAttempt();
		upscaler_.BeginHistory();
	}
	TellPick();
}
bool Changes::Settle(const Control::UpscalerFacts& seen) {
	std::lock_guard lock(mutex_);
	const auto run = upscaler_.Session().Now();
	const auto now = choices_.Now();
	if (!choices_.Picks() || seen.upscaler != now.upscaler || Upscale::StopAhead(run)) return false;
	if (!TakeStartsChoice()) return false;
	if (run.kind == now.upscaler && run.phase == Upscale::Phase::Running) pick_.Runs(now.upscaler);
	if (const auto gone = Control::WhyGone(seen); gone && run.kind == now.upscaler && run.failed != Upscale::FailedAt::None && !seen.gpu_stuck) {
		pick_.Failed(now.upscaler, gone->why, gone->passes, NeedOf(now.upscaler, now)); // (stuck: no other could start either)
	}
	const auto next = Pick(now);
	if (next != now.upscaler) {
		LogJson("{\"event\":\"upscaler_picked\",\"chosen\":\"%s\",\"before\":\"%s\",\"runs\":\"%s\"}", UpscalerKey(pick_.Chosen()), UpscalerKey(now.upscaler), UpscalerKey(next));
		ApplyNow({.upscaler = next});
	}
	TellPick();
	return next != now.upscaler;
}

void Changes::ForgetRefusal() {
	refusal_.Forget();
	choices_.ForgetStandIn();
}

void Changes::SetFrameGen(FrameGenMode mode) {
	std::lock_guard lock(mutex_);
	SetFrameGenNow(mode);
}
// The automatic start's, unless the player has chosen since `choices` (AutomaticStart::FrameGenChoices).
bool Changes::StartFrameGen(FrameGenMode mode, unsigned choices) {
	std::lock_guard lock(mutex_);
	if (choices_.Automatic().FrameGenChoices() != choices) return false;
	SetFrameGenNow(mode);
	return true;
}
void Changes::SetFrameGenNow(FrameGenMode mode) {
	namespace MF = Control::Mako; // (Selected: the device has the semaphore its own program needs)
	const auto can = [&] {
		if (mode == FrameGenMode::Lsfg) return Control::Lsfg::Offered();
		if (mode == FrameGenMode::Xefg && !Control::Xefg::FilesThere()) return false;
		return choices_.Offered() ? !IsMako(mode) || MF::Selected() || MF::LocalSelected() : IsMako(mode) && MF::Selected();
	};
	if (mode != FrameGenMode::Off && !can()) return;
	if (const auto taken = Control::AtTitleCadence(mode, title_.Profile().framegen.dynamic_only); taken != mode) {
		Choices::SayOnlyDynamic(std::exchange(mode, taken));
	} else {
		Control::ClearFallback("framegen_cadence"); // (runs as asked)
	}
	choices_.Automatic().FrameGenChosen(); // (by the player, or by the automatic start itself)
	choices_.Change([&](Control::Choices& c) { c.framegen = mode; });
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\"}", FrameGenName(mode));
	guides_.Stage().Choose(guides_.Chosen()); // (after the choice is stored; the rows are told from there)
}

void Changes::SetRenderSize(const RenderResolution::Choice& row, bool now) {
	std::lock_guard lock(mutex_);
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
	if (row.kind == RenderResolution::Kind::Scale) { // (Frames::BestSizeFound applies it. Until then a frame can be larger than the images of an upscaler of Kyty's: it goes without)
		title_.Table().FindBest();
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", key.c_str());
		return;
	}
	const auto s = Control::WithRow(choices_.Now(), row, choices_.Facts());
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", key.c_str(), s.level);
	ApplyNow({.render = {{.preset = s.preset, .level = s.level}}});
}
// The upscaler starts again for the new size; until it is there the game's TAA stays (Frames::LastPassCanTake).
void Changes::FollowModeSizes() {
	std::lock_guard lock(mutex_);
	if (!choices_.TakeWritten()) return;
	upscaler_.BeginHistory();
	if (Upscale::StopNeeded(upscaler_.Session().Now(), choices_.Now().upscaler != UpscalerKind::Game)) upscaler_.AskStop();
}
bool Changes::CanChange() {
	return choices_.Offered() || title_.PssrSession();
}
void Changes::FindBestAgain() {
	const auto now = choices_.Now();
	if (now.upscaler != UpscalerKind::Game) return; // (it would lose the picture for as long as is looked: SetRenderSize)
	if (choices_.TableMapped() && now.row == RenderResolution::Kind::Scale) title_.Table().FindBest();
}

void Changes::SetSharpen(int step) {
	std::lock_guard lock(mutex_);
	emulator_.set_sharpen_step(step, false);
	choices_.PassSharpenOn(); // (to the upscaler in use; the game's own on a title without a profile)
}

void Changes::SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	choices_.Change([&](Control::Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}

void Changes::SetToneCurve(Control::ToneCurve curve) { // (the game makes its table anew in every frame, so the next one has it)
	choices_.Change([&](Control::Choices& c) { c.tone_curve = curve; });
	LogJson("{\"event\":\"settings\",\"tone_curve\":\"%s\"}", Control::OptionValue(Control::RowKey::ToneCurve, static_cast<int>(curve)));
}

// Once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to the upscaler). On a thread of its
// own: it waits.
void Changes::SetFrameGenWhenSlow(FrameGenMode mode, unsigned choices, const std::atomic<int>& frames) {
	const auto fps = choices_.Automatic().WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps || !StartFrameGen(mode, choices)) return;
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(mode), *fps);
}

// KYTY_FRAMEGEN=auto: with the first real frame the count begins that decides whether the game is slow enough for it.
void Changes::FirstPacketTaken() {
	if (!choices_.Automatic().FrameGenWhenSlow()) return;
	const unsigned choices = choices_.Automatic().FrameGenChoices(); // (before it is taken)
	const auto     fg      = choices_.Automatic().TakeFrameGen();
	if (fg != FrameGenMode::Off) std::thread([=, this] { SetFrameGenWhenSlow(fg, choices, frames_.Packets().Upscaled()); }).detach();
}
void Changes::InputProven() {
	const unsigned     choices = choices_.Automatic().FrameGenChoices(); // (before it is taken: a choice of the player's from here on stands)
	const FrameGenMode fg      = choices_.Automatic().TakeFrameGen();
	{
		std::lock_guard lock(mutex_);
		if (const auto up = choices_.Automatic().TakeUpscaler()) { // (nothing when the player has chosen one)
			ApplyNow({.upscaler = *up});
			LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(*up));
		}
	}
	if (fg == FrameGenMode::Off) return;
	if (choices_.Automatic().FrameGenWhenSlow()) {
		SetFrameGenWhenSlow(fg, choices, title_.Check().GoodFrames());
	} else if (StartFrameGen(fg, choices)) {
		LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
	}
}

} // namespace Picture::Run
