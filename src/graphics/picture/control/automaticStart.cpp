#include "graphics/picture/control/automaticStart.h"

namespace Picture::Control {

void AutomaticStart::Wait(const Start& start, bool framegen_when_slow) {
	upscaler_  = start.automatic_upscaler;
	when_slow_ = framegen_when_slow;
	if (start.framegen_waits) framegen_ = start.automatic_framegen;
	if (chosen_.load() != 0) framegen_ = FrameGenMode::Off; // (FrameGenChosen counts first: one of the two sees the other)
	upscaler_waits_ = start.automatic;
}

void AutomaticStart::FrameGenChosen() {
	chosen_.fetch_add(1);
	framegen_.store(FrameGenMode::Off);
}

std::optional<UpscalerKind> AutomaticStart::TakeUpscaler() {
	return upscaler_waits_.exchange(false) ? std::optional(upscaler_.load()) : std::nullopt;
}
FrameGenMode AutomaticStart::TakeFrameGen() {
	return framegen_.exchange(FrameGenMode::Off);
}

std::optional<double> AutomaticStart::WaitUntilSlow(const std::atomic<int>& frames, const Time& time) const {
	constexpr int    kSettles = 15, kWindow = 10; // seconds: a helper needs about ten to start
	constexpr double kSlow    = 50.0, kRuns = 1.0; // frames a second: below 60 with some room, and not a loading screen or a pause
	const unsigned   before   = chosen_.load();
	time.sleep(kSettles);
	for (int window = 0; chosen_.load() == before; window++) {
		const int    first = frames.load();
		const double start = time.now();
		time.sleep(kWindow);
		const double fps = (frames.load() - first) / (time.now() - start);
		if (window < 3 || window % 30 == 0) LogJson("{\"event\":\"auto_framegen\",\"real_fps\":%.1f}", fps);
		if (fps > kRuns && fps < kSlow && chosen_.load() == before) return fps;
	}
	return std::nullopt;
}

} // namespace Picture::Control
