#include "graphics/picture/control/frameGenStatus.h"

namespace Picture::Control {

const char* FrameGenWaitsFor(const Picture::FrameGen::Machine& now) {
	using Picture::FrameGen::Why;
	if (!Picture::FrameGen::Asks(now.state)) return "";
	switch (now.why) {
		case Why::None: break;
		case Why::Frame: return kFirstScene;
		case Why::Unusable: return kUnusable;
		case Why::Upscaler: return "the upscaler starts first";
		case Why::Measuring: return kLearnsPicture;
		case Why::Memory:
		case Why::GpuWindow: // (the same memory on this board)
		case Why::Pressure:
		case Why::Settling: return kWaitsForMemory;
		case Why::Stuck: return "frame generation got stuck twice. Restart the game to use it again";
		case Why::LastRun: return "the images of its last run are still in use";
	}
	return "";
}

FrameGenRows FrameGenShortfalls(const Picture::FrameGen::Machine& now, const std::string& asked, const std::string& trouble) {
	FrameGenRows rows;
	if (now.state == Picture::FrameGen::State::Failed) rows.failed = Shortfall {.asked = asked, .running = "Off", .why = trouble};
	if (const std::string why = FrameGenWaitsFor(now); !why.empty()) rows.waits = Shortfall {.asked = asked, .running = "paused", .why = why, .waits = true};
	return rows;
}

std::optional<Shortfall> HudWithTheScene(HudMiss miss) {
	if (miss == HudMiss::None) return std::nullopt;
	return Shortfall {.asked   = "",
	                  .running = "The HUD can move with the scene in generated frames",
	                  .why     = miss == HudMiss::NoMemory ? "there was not enough memory to keep it apart" : "this version of the game draws it in a way Kyty doesn't know"};
}

} // namespace Picture::Control
