#include "graphics/picture/run/choices.h"

#include <atomic>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/lsfgSwitches.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/startPlan.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/upscalers.h"

namespace Picture::Run {

namespace {
using Control::Because;
using Control::FrameGenMode;
using Control::FrameGenName;
using Control::UpscalerKind;
using Control::UpscalerName;

// MAKO FG or LSFG chosen at the start needs no title profile, so it is here before Load, which may never be called.
Control::Choices First(const Control::Switches& switches) {
	namespace MF = Control::Mako;
	Control::Choices c;
	c.despeckle = switches.despeckle.value_or(c.despeckle);
	c.tone_curve = switches.tone_curve;
	if (MF::Selected()) c.framegen = MF::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako;
	if (Control::Lsfg::Selected()) c.framegen = FrameGenMode::Lsfg;
	return c;
}
} // namespace

Choices::Choices(Title& title, const Emulator& emulator): title_(title), emulator_(emulator), choices_(First(title.Switches())) {
	if (const auto& start = title.Switches().start; !start.automatic) switched_off_ = start.refused;
}

Control::Mode Choices::Mode() const {
	const auto fixed = title_.Switches().mode;
	if (fixed != Control::Mode::Off && fixed != Control::Mode::Hlx) return fixed;
	const auto upscaler = Now().upscaler;
	const bool nowhere  = Upscale::Of(upscaler).server == Upscale::Server::InFrame &&
	                     (copy_off_.load(std::memory_order_relaxed) || NoPlaceInFrame().code != Control::Because::None); // (the game's own runs, and Notices says so)
	return upscaler == UpscalerKind::Game || nowhere ? Control::Mode::Off : Control::Mode::Hlx;
}

Control::Start Choices::LoadNow() {
	// (Frame generation can be chosen in the menu before this: MAKO FG needs no profile, and Off none either.)
	auto start = Control::StartWith(Now(), title_.Switches().start,
	                                {.sizing                = title_.Sizing(),
	                                 .written_level         = title_.Written().Now(),
	                                 .dynamic_framegen_only = title_.Profile().framegen.dynamic_only,
	                                 .framegen_chosen       = automatic_.FrameGenChoices() != 0,
	                                 .library_missing       = [this](UpscalerKind up) { return LibraryMissing(up); }});
	Change([&](Control::Choices& c) {
		const auto framegen = c.framegen;
		Control::TakeStart(start, &c);
		if (automatic_.FrameGenChoices() != 0) c.framegen = framegen; // (chosen meanwhile, if only now)
	});
	automatic_.Wait(start, title_.Switches().start.framegen_when_slow);
	if (start.stood_in_for != UpscalerKind::Game) stood_in_for_ = start.stood_in_for;
	if (start.find_best) title_.Table().FindBest();
	if (start.refused_framegen != FrameGenMode::Off) SayOnlyDynamic(start.refused_framegen);
	PassSharpenOn(); // (before the line below: it has the sharpness in use)
	Control::LogStart(start, Now());
	return start;
}
// The size that the loader writes into the game's mode table is one of the choices. Before it is there nothing is chosen: the menu and the status line ask that early,
// the game's passes come later.
void Choices::Load() {
	if (!title_.SizesKnown()) return;
	(void)start_.Get([this] { return LoadNow(); });
}
// A TAA is seen only once the game draws in 3D. Its profile is for this title and version (the run script chose it), so the settings are there from
// the start; nothing is replaced before the pass has been found and checked.
bool Choices::Offered() {
	if (title_.Profile().taa) {
		Load();
		return true;
	}
	return title_.Running() == Title::Code::Profiled;
}
bool Choices::LibraryMissing(UpscalerKind upscaler) const {
	return library_missing_[static_cast<size_t>(upscaler)].Get([&] { return Upscale::LibraryMissing(title_.Switches().helper.paths, upscaler); });
}

bool Choices::TakeWritten() {
	const std::scoped_lock lock(written_);
	if (!title_.ReadWritten()) return false;
	const int written = title_.Written().Now(), to = written > 0 ? written : Titles::kNoLevel;
	if (to == Now().level) return false;
	RenderAt(to);
	return true;
}
bool Choices::FollowWritten(int seen) {
	const std::scoped_lock lock(written_);
	if (!title_.Written().Follow(seen)) return false;
	RenderAt(seen);
	return true;
}
void Choices::RenderAt(int level) {
	Change([&](Control::Choices& c) {
		c.level  = level;
		c.preset = level >= 0 ? Titles::PresetOfLevel(level, Control::LevelTarget(c), title_.SizingNow()) : Titles::Preset::Dynamic;
	});
}
void Choices::PassSharpenOn() {
	const int          step = emulator_.sharpen_step();
	UpscalerKind       up   = UpscalerKind::Game;
	Change([&](Control::Choices& c) {
		up          = c.upscaler;
		c.sharpness = up != UpscalerKind::Game ? step : -1;
	});
	// (one that works in the game's frame sharpens as the game asks, and leaves the row's steps to the filter)
	const bool kyty = up != UpscalerKind::Game && Upscale::Of(up).server != Upscale::Server::InFrame;
	emulator_.set_sharpen_step(step, kyty);
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step, Control::SharpenTarget(step, kyty),
	        UpscalerName(up), !kyty && step > 0 ? step * 10 : 0);
}
void Choices::SayOnlyDynamic(FrameGenMode asked) {
	Control::ReportFallback("framegen_cadence", {.asked = FrameGenName(asked), .runs = Control::RunsAs(ModeOf(Of(asked).maker, true)), .why = {Control::Because::DynamicOnly}});
}

Control::ChangeFacts Choices::Facts() const {
	const Size live = title_.LiveSize(); // (once: another request can come)
	return {.sizing = title_.SizingNow(), .written_level = title_.Written().Now(), .live_level = Titles::LevelToSet(live), .sized_live = live != Size {},
	        .best_level = title_.Table().BestLevel()};
}
// With the game's own upscaler no level is kept of a size that is set in play: it is asked for when one of Kyty's is to start.
Control::Settings Choices::Sized(Control::Settings s) const {
	if (s.level < 0) s.level = title_.LiveLevel();
	return s;
}
bool Choices::AtLastPassWith(const Control::Settings& s) const {
	if (!title_.Profile().last_pass || title_.PssrSession()) return false;
	return s.level < 0 ? title_.LiveLevel() > 0 : s.level > 0 && title_.SizeIsSet(); // (asked at every pass: the live size only where it counts)
}
bool Choices::UpscalesAtLastPass() const {
	return AtLastPassWith(Now()) && Upscales();
}
Control::Cause Choices::NoPlaceInFrame() const {
	const auto& qssr = title_.Switches().qssr;
	if (emulator_.pro_mode()) return {Because::NotInPro};
	if (title_.PssrSession()) return qssr.pssr ? Control::Cause {} : Control::Cause {Because::OffBy, "KYTY_QSSR_PSSR=0"};
	if (!title_.Profile().last_pass || title_.ExactInputs() == nullptr) return {Because::NotHere};
	if (!qssr.taa) return {Because::OffBy, "KYTY_QSSR_TAA=0"};
	const auto now = Sized(Now());
	if (now.level == 0) return {Because::SizeRefused, "2160p"}; // (the game's last pass has nothing to gain there)
	return AtLastPassWith(now) ? Control::Cause {} : Control::Cause {Because::NeedsFixed, Control::UpscalerName(now.upscaler)};
}
Control::Cause Choices::AgainstInFrame() const {
	if (auto off = Control::QssrNotAllowed(title_.Switches().qssr); off.code != Because::None) return off;
	const auto            again = Although();
	const std::lock_guard lock(copy_mutex_);
	return Control::AgainstCopy(copy_, again);
}
std::string Choices::UntestedInFrame() const {
	const std::lock_guard lock(copy_mutex_);
	return copy_.untested;
}
std::string Choices::Although() const {
	const std::lock_guard lock(copy_mutex_);
	return tried_again_ ? copy_.bad_end : title_.Switches().qssr.again;
}
std::string Choices::AlthoughKept() const {
	if (in_frame_ran_) return "";
	auto                  word = Although();
	const std::lock_guard lock(copy_mutex_);
	return copy_.copy == Upscale::Qssr::Copy::NotKnownYet || word == copy_.bad_end ? word : ""; // (not known yet: how the last run ended is not either)
}
void Choices::CopyIs(const Upscale::Qssr::CopyFacts& facts) {
	{
		const std::lock_guard lock(copy_mutex_);
		copy_ = facts;
	}
	copy_off_ = AgainstInFrame().code != Because::None;
}
void Choices::TryAgain() {
	{
		const std::lock_guard lock(copy_mutex_);
		tried_again_ = true;
	}
	copy_off_ = AgainstInFrame().code != Because::None;
}
Control::Cause Choices::Against(UpscalerKind upscaler) const {
	const auto& d = Upscale::Of(upscaler);
	if (d.server == Upscale::Server::InFrame) {
		auto copy = AgainstInFrame();
		return copy.code != Because::None ? copy : NoPlaceInFrame();
	}
	if (LibraryMissing(upscaler)) return {d.comes == Upscale::Library::BuiltHere ? Because::NotSetUp : Because::NotInFiles};
	if (d.server == Upscale::Server::Helper && !Upscale::HelperSetUp(title_.Switches().helper.paths)) return {Because::FilesMissing};
	return {};
}
bool Choices::Picks() const {
	const auto& s = title_.Switches();
	return s.qssr.on && s.qssr.pick && (s.mode == Control::Mode::Off || s.mode == Control::Mode::Hlx) && title_.PssrSession();
}
UpscalerKind Choices::Chosen() const {
	if (Picks() && PlayerKnown()) return static_cast<UpscalerKind>(player_.load());
	if (const auto off = switched_off_.load(); off != UpscalerKind::Game) return off;
	const auto now = Now().upscaler, asked = StoodInFor();
	return asked != UpscalerKind::Game && now == Upscale::Of(asked).stand_in ? asked : now;
}
UpscalerKind Choices::Kept() const {
	return Picks() || switched_off_ != UpscalerKind::Game ? Chosen() : Now().upscaler;
}
bool Choices::RefusesSdr() const {
	return Upscale::Of(Now().upscaler).server == Upscale::Server::InFrame && UpscalesAtLastPass() && title_.LastPassSeen() && !title_.LastPassIsHdr();
}
int Choices::LinesWith(const Control::Settings& s) const {
	const bool packets = title_.PssrSession(); // (a packet's output is 4K, but for a while in some titles: Pssr::GoodOutput)
	if (packets && KeepsOutput(s)) return Titles::kFullLines;
	if (!packets && !AtLastPassWith(s)) return static_cast<int>(Control::TargetSize(s, Output()).h);
	const int lines = Control::TargetLines(s, Titles::kFullLines);
	return lines < static_cast<int>(Titles::LevelSize(Sized(s).level).h) ? Titles::kFullLines : lines; // (Upscale::OutputNote::KeptForRender)
}
Control::Sizes Choices::SizesWith(const Control::Settings& s) const {
	const auto level = Titles::LevelSize(Sized(s).level);
	return {level.h != 0 ? static_cast<int>(level.h) : Titles::kFullLines, LinesWith(s)};
}
void Choices::OutputKept(const Control::Settings& of, bool kept) {
	kept_.store(kept ? SizeChoice {of.level, of.output_h} : SizeChoice {});
}
bool Choices::KeepsOutput(const Control::Settings& s) const {
	return s.output_h != 0 && kept_.load() == SizeChoice {s.level, s.output_h};
}
int Choices::PassLines() const {
	const auto seen = LastOutput();
	if (seen == Size {} || seen == Titles::kFullOutput || title_.PssrSession() || AtLastPassWith(Now()) || emulator_.writes_own_target()) return 0;
	return static_cast<int>(seen.h);
}
int Choices::LevelOf(Titles::Preset preset) const {
	const auto now = Now();
	return preset == Titles::Preset::Custom && title_.SizingNow().Known() ? now.level : Titles::LevelOfPreset(preset, Control::LevelTarget(now), title_.SizingNow());
}
int Choices::RestartForSize() const {
	if (!title_.Profile().start_sizes || title_.LiveLevel() > 0) return 0;
	return Titles::RestartForSize(title_.Plan().applied, title_.Switches().title.player_preset, Now().upscaler != UpscalerKind::Game);
}
bool Choices::OutputUnused() const {
	const auto now = Now();
	// (each packet of PSSR brings its render size; an engine that takes the output itself writes at it)
	if (now.output_h == 0 || now.level >= 0 || title_.PssrSession() || emulator_.writes_own_target()) return false;
	const auto seen = LastOutput(); // (a game can write that height by itself, and before a frame has come nobody knows)
	return seen != Size {} && static_cast<int>(seen.h) != now.output_h;
}

Size Choices::LastOutput() const {
	const uint32_t o = output_.load(std::memory_order_relaxed);
	return {o >> 16u, o & 0xffffu};
}
Size Choices::Output() const {
	const auto out = LastOutput();
	return out != Size {} ? out : Titles::kFullOutput;
}
Size Choices::Target() const {
	return Control::TargetSize(Now(), Output());
}

} // namespace Picture::Run
