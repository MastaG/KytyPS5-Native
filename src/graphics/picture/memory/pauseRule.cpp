#include "graphics/picture/memory/pauseRule.h"

namespace Picture::Memory {

bool PauseRule::MustPause(const SystemMemory& now) {
	if (now.available < 0) return false;
	back_.Runs();
	if (!pressure_.TooMuch(now)) return false;
	back_.Lost();
	return true;
}

PauseRule::Wait PauseRule::StillWaits(const SystemMemory& now, long need) {
	const Wait wait = back_.StillWaits(now, need);
	if (wait == Wait::None) pressure_.Reset();
	return wait;
}

} // namespace Picture::Memory
