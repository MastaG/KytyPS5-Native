#include "graphics/picture/memory/returnRule.h"

#include <algorithm>

#include "graphics/picture/memory/room.h"

namespace Picture::Memory {

void ReturnRule::Runs() {
	if (++ran_ % pace_.long_run == 0 && ran_ > pace_.long_run) needed_ = std::max(needed_ / 2, pace_.calm);
}

void ReturnRule::Lost(long need) {
	const bool lasted = ran_ >= pace_.long_run;
	if (!lasted) needed_ = std::min(needed_ * 2, pace_.most_calm);
	lost_at_ = lasted ? need : std::min(lost_at_, need);
	calm_ = ran_ = 0;
}

ReturnRule::Wait ReturnRule::StillWaits(const SystemMemory& now, long need, long given_back) {
	if (need < lost_at_) { // (less than all that did not last, as with a smaller picture: that has not been tried)
		lost_at_ = need;
		needed_  = pace_.calm;
	}
	const Room room    = Judge(now, need + pace_.margin_mib, given_back);
	const Wait blocked = room == Room::GpuFull       ? Wait::GpuWindow
	                     : room == Room::NoMemory    ? Wait::Memory
	                     : now.stall >= kCalmStall   ? Wait::Pressure
	                                                 : Wait::None;
	calm_ = blocked == Wait::None ? calm_ + 1 : 0;
	if (blocked != Wait::None) return blocked;
	if (calm_ < needed_) return Wait::Settling;
	calm_ = ran_ = 0;
	return Wait::None;
}

} // namespace Picture::Memory
