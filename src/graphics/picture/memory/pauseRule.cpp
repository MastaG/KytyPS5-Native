#include "graphics/picture/memory/pauseRule.h"

namespace Picture::Memory {

bool PauseRule::Chosen(bool on, const SystemMemory& now) {
	const long headroom = now.Headroom();
	const bool paused   = on && headroom >= 0 && headroom < kResumeMiB;
	paused_.store(paused);
	return paused;
}

void PauseRule::NotChecked() {
	calm_      = 0;
	last_wait_ = Wait::None;
}

// Looked at anew at every check: an upscaler that has started may leave too little memory, and then that is the reason.
PauseRule::Wait PauseRule::WaitsFor(bool upscaler_starting, const SystemMemory& now) {
	const Wait blocked = upscaler_starting              ? Wait::Upscaler
	                     : now.Headroom() < kResumeMiB  ? Wait::Memory
	                     : now.stall >= kResumeStall    ? Wait::Pressure
	                                                    : Wait::None;
	calm_ = blocked == Wait::None ? calm_ + 1 : 0;
	return blocked == Wait::None && calm_ < kCalmChecks ? Wait::Settling : blocked;
}

PauseRule::Answer PauseRule::Check(bool upscaler_starting, const SystemMemory& now) {
	if (now.Headroom() < 0) return {};
	if (upscaler_starting) paused_.store(true);
	if (!paused_.load()) {
		stalled_ = now.stall > kPauseStall ? stalled_ + 1 : 0;
		if (now.Headroom() >= kPauseMiB && stalled_ < kStallChecks) return {};
		calm_ = 0;
		paused_.store(true);
		return {Step::Pauses};
	}
	const Wait wait       = WaitsFor(upscaler_starting, now);
	const bool new_reason = wait != last_wait_;
	last_wait_            = wait;
	if (wait != Wait::None) return {Step::Waits, wait, new_reason};
	calm_ = 0;
	paused_.store(false);
	return {Step::Resumes};
}

} // namespace Picture::Memory
