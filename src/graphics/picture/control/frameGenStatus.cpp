#include "graphics/picture/control/frameGenStatus.h"

namespace Picture::Control {

bool PauseIsNews(const Fallback& f) {
	if (f.state == FallbackState::NotNeeded) return false;
	if (f.row == "framegen_room") return true;
	if (f.row != "framegen_pause") return false;
	switch (f.code) {
		case Because::None:
		case Because::FirstScene:
		case Because::SceneUnusable:
		case Because::UpscalerFirst:
		case Because::Learning:
		case Because::LastRun: return false;
		default: return true;
	}
}

Because BecauseOf(Picture::FrameGen::Trouble trouble) {
	using Picture::FrameGen::Trouble;
	switch (trouble) {
		case Trouble::None: break;
		case Trouble::Format: return Because::PictureFormat;
		case Trouble::Guides: return Because::GameGuides;
		case Trouble::TooSlow: return Because::FramesLate;
		case Trouble::Stopped: return Because::Stopped;
		case Trouble::NoStart: return Because::NoStart;
		case Trouble::NotThisSize: return Because::NotThisSize;
		case Trouble::OnlyDouble: return Because::NoDynamic;
		case Trouble::NoFiles: return Because::FramegenFiles;
		case Trouble::NoProton: return Because::FramegenProton;
	}
	return Because::None;
}

Because FrameGenWaitsFor(const Picture::FrameGen::Machine& now) {
	using Picture::FrameGen::Why;
	if (!Picture::FrameGen::Asks(now.state)) return Because::None;
	switch (now.why) {
		case Why::None: break;
		case Why::Frame: return Because::FirstScene;
		case Why::Unusable: return Because::SceneUnusable;
		case Why::Upscaler: return Because::UpscalerFirst;
		case Why::Measuring: return Because::Learning;
		case Why::Memory:
		case Why::GpuWindow: // (the same memory on this board)
		case Why::Pressure:
		case Why::Settling: return Because::Memory;
		case Why::Stuck: return Because::FramegenStuck;
		case Why::LastRun: return Because::LastRun;
		case Why::Late: return Because::NoAnswer;
		case Why::Format: return Because::PictureFormat;
		case Why::Frames:
		case Why::TooSlow: break; // (Stage::Told)
	}
	return Because::None;
}

FrameGenRows FrameGenShortfalls(const Picture::FrameGen::Machine& now, const std::string& asked, Picture::FrameGen::Trouble trouble) {
	using Picture::FrameGen::State;
	using Picture::FrameGen::Why;
	FrameGenRows rows;
	if (now.state == State::Failed) rows.failed = Shortfall {.asked = asked, .runs = RunsAs(FrameGenMode::Off), .why = {BecauseOf(trouble)}, .keeps = now.why == Why::Frames};
	const bool unfit = Picture::FrameGen::MayRun(now.state) && (now.why == Why::Frames || now.why == Why::TooSlow);
	if (const auto why = unfit ? BecauseOf(trouble) : FrameGenWaitsFor(now); why != Because::None) rows.waits = Shortfall {.asked = asked, .why = {why}, .state = FallbackState::Paused};
	return rows;
}

std::optional<Shortfall> HudWithTheScene(HudMiss miss) {
	if (miss == HudMiss::None) return std::nullopt;
	return Shortfall {.runs = {.name = "The HUD may move"}, .why = {miss == HudMiss::NoMemory ? Because::HudNoMemory : Because::HudUnknown}};
}

} // namespace Picture::Control
