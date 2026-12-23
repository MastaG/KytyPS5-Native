#include "graphics/picture/memory/pauseRule.h"

#include <algorithm>

#include "graphics/picture/memory/room.h"

namespace Picture::Memory {

bool PauseRule::MustPause(const SystemMemory& now) {
	if (now.available < 0) return false;
	ran_++;
	if (ran_ >= kLongRun) needed_ = kCalmChecks;
	if (!pressure_.TooMuch(now)) return false;
	if (ran_ < kLongRun) needed_ = std::min(needed_ * 2, kMostCalmChecks);
	calm_ = ran_ = 0;
	return true;
}

PauseRule::Wait PauseRule::StillWaits(const SystemMemory& now, long need) {
	const Room room    = Judge(now, need + kMarginMiB, 0);
	const Wait blocked = room == Room::GpuFull         ? Wait::GpuWindow
	                     : room == Room::NoMemory      ? Wait::Memory
	                     : now.stall >= kResumeStall   ? Wait::Pressure
	                                                   : Wait::None;
	calm_ = blocked == Wait::None ? calm_ + 1 : 0;
	if (blocked != Wait::None) return blocked;
	if (calm_ < needed_) return Wait::Settling;
	calm_ = ran_ = 0;
	pressure_.Reset();
	return Wait::None;
}

} // namespace Picture::Memory
