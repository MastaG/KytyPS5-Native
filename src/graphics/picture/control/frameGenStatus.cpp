#include "graphics/picture/control/frameGenStatus.h"

#include "graphics/picture/framegen/unusableFrames.h"

namespace Picture::Control {

namespace {
constexpr const char* kUpscalerFirst = "the upscaler starts first";
constexpr const char* kLateAnswer    = "no answer in time. It starts by itself";
constexpr const char* kLastRun       = "the images of its last run are still in use";
} // namespace

bool PauseIsNews(const Fallback& f) {
	if (f.running == kFrameGenIdle) return false;
	if (f.row == "framegen_room") return true;
	if (f.row != "framegen_pause") return false;
	for (const char* usual: {kFirstScene, kUnusable, kUpscalerFirst, kLearnsPicture, kLastRun}) {
		if (f.why == usual) return false;
	}
	return !f.why.empty();
}

const char* FrameGenWaitsFor(const Picture::FrameGen::Machine& now) {
	using Picture::FrameGen::Why;
	if (!Picture::FrameGen::Asks(now.state)) return "";
	switch (now.why) {
		case Why::None: break;
		case Why::Frame: return kFirstScene;
		case Why::Unusable: return kUnusable;
		case Why::Upscaler: return kUpscalerFirst;
		case Why::Measuring: return kLearnsPicture;
		case Why::Memory:
		case Why::GpuWindow: // (the same memory on this board)
		case Why::Pressure:
		case Why::Settling: return kWaitsForMemory;
		case Why::Stuck: return "frame generation got stuck twice. Restart the game to use it again";
		case Why::LastRun: return kLastRun;
		case Why::Late: return kLateAnswer;
		case Why::Format: return Words(Picture::FrameGen::Unfit::Format);
		case Why::Frames:
		case Why::TooSlow: break; // (the generator's words)
	}
	return "";
}

FrameGenRows FrameGenShortfalls(const Picture::FrameGen::Machine& now, const std::string& asked, const std::string& trouble) {
	FrameGenRows rows;
	if (now.state == Picture::FrameGen::State::Failed) rows.failed = Shortfall {.asked = asked, .running = "Off", .why = trouble, .keeps = now.why == Picture::FrameGen::Why::Frames};
	const bool unfit = Picture::FrameGen::MayRun(now.state) && (now.why == Picture::FrameGen::Why::Frames || now.why == Picture::FrameGen::Why::TooSlow);
	if (const std::string why = unfit ? trouble : FrameGenWaitsFor(now); !why.empty()) rows.waits = Shortfall {.asked = asked, .running = "paused", .why = why, .waits = true};
	return rows;
}

std::optional<Shortfall> HudWithTheScene(HudMiss miss) {
	if (miss == HudMiss::None) return std::nullopt;
	return Shortfall {.asked   = "",
	                  .running = "The HUD can move with the scene in generated frames",
	                  .why     = miss == HudMiss::NoMemory ? "there was not enough memory to keep it apart" : "this version of the game draws it in a way Kyty doesn't know"};
}

} // namespace Picture::Control
