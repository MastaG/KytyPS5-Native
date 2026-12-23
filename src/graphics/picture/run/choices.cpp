#include "graphics/picture/run/choices.h"

#include <atomic>
#include <cstdint>

#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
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
using Control::FrameGenMode;
using Control::UpscalerKind;
using Control::UpscalerName;

// MAKO FG chosen at the start needs no title profile, so it is here before Load, which may never be called.
Control::Choices First(const Control::Switches& switches) {
	namespace MF = Control::Mako;
	Control::Choices c;
	c.despeckle = switches.despeckle.value_or(c.despeckle);
	if (MF::Selected()) c.framegen = MF::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako;
	return c;
}
} // namespace

Choices::Choices(Title& title, const Emulator& emulator): title_(title), emulator_(emulator), choices_(First(title.Switches())) {}

Control::Mode Choices::Mode() const {
	const auto fixed = title_.Switches().mode;
	if (fixed != Control::Mode::Off && fixed != Control::Mode::Hlx) return fixed;
	return Now().upscaler == UpscalerKind::Game ? Control::Mode::Off : Control::Mode::Hlx;
}

Control::Start Choices::LoadNow() {
	auto start = Control::StartWith(Now(), title_.Switches().start,
	                                {.sizing                = title_.Sizing(),
	                                 .written_level         = title_.Written().Now(),
	                                 .dynamic_framegen_only = title_.Profile().framegen.dynamic_only,
	                                 .full_missing          = [this] { return FullFilesMissing(); }});
	Change([&](Control::Choices& c) { Control::TakeStart(start, &c); });
	automatic_.Wait(start, title_.Switches().start.framegen_when_slow);
	if (start.full_missing) full_missing_ = true;
	if (start.find_best) title_.Table().FindBest();
	if (start.framegen_dynamic) SayOnlyDynamic();
	PassSharpenOn(); // (before the line below: it has the sharpness in use)
	Control::LogStart(start, Now());
	return start;
}
void Choices::Load() {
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
bool Choices::FullFilesMissing() const {
	return full_files_missing_.Get([this] { return Upscale::LibraryMissing(title_.Switches().helper.paths, Upscale::Kind::HlxFull); });
}
bool Choices::DlssFilesMissing() const {
	return dlss_files_missing_.Get([this] { return Upscale::LibraryMissing(title_.Switches().helper.paths, Upscale::Kind::HlxDlss); });
}

void Choices::RenderAt(int level) {
	Change([&](Control::Choices& c) {
		c.level  = level;
		c.preset = Titles::PresetOfLevel(level, Control::TargetLines(c), title_.Sizing());
	});
}
void Choices::PassSharpenOn() {
	const int          step = emulator_.sharpen_step();
	UpscalerKind       up   = UpscalerKind::Game;
	Change([&](Control::Choices& c) {
		up          = c.upscaler;
		c.sharpness = up != UpscalerKind::Game ? step : -1;
	});
	const bool kyty = up != UpscalerKind::Game;
	emulator_.set_sharpen_step(step, kyty);
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step, Control::SharpenTarget(step, kyty),
	        UpscalerName(up), !kyty && step > 0 ? step * 10 : 0);
}
void Choices::SayOnlyDynamic() {
	Control::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
	                        "this game supports only the dynamic mode");
}

Control::ChangeFacts Choices::Facts() const {
	return {.sizing = title_.Sizing(), .written_level = title_.Written().Now(), .best_level = title_.Table().BestLevel()};
}
bool Choices::UpscalesAtLastPass() const {
	return title_.SizedAtStart() && title_.Profile().last_pass && Now().level > 0 && Upscales() && !title_.PssrSession();
}
int Choices::LevelOf(Titles::Preset preset) const {
	const auto now = Now();
	return preset == Titles::Preset::Custom && title_.Sizing().Known() ? now.level : Titles::LevelOfPreset(preset, Control::TargetLines(now), title_.Sizing());
}
int Choices::RestartForSize() const {
	if (!title_.Profile().start_sizes) return 0;
	return Titles::RestartForSize(title_.Plan().applied, title_.Switches().title.player_preset, Now().upscaler != UpscalerKind::Game);
}
bool Choices::OutputUnused() const {
	const auto now = Now();
	// (each packet of PSSR brings its render size; an engine that takes the output itself writes at it)
	return now.output_h != 0 && now.level < 0 && !title_.PssrSession() && !emulator_.writes_own_target();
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
