#include "graphics/picture/memory/pressure.h"

#include <algorithm>
#include <utility>

namespace Picture::Memory {

bool Pressure::TooMuch(const SystemMemory& now) {
	if (now.available < 0) return false;
	short_ = Short(now) ? short_ + 1 : 0;
	gone_  = now.available < kGoneMiB ? gone_ + 1 : 0;
	if (short_ < kChecks && gone_ < gone_checks_) return false;
	Reset();
	return true;
}

bool SecondPressure::TooMuch(SystemMemory now, bool first_holds) {
	now.stall = 0;
	if (std::exchange(first_held_, first_holds) && !first_holds) {
		pressure_.Reset();
		waits_ = 0;
	}
	if (!first_holds) return pressure_.TooMuch(now);
	if (pressure_.TooMuch(now) || (waits_ != 0 && Pressure::Short(now))) return ++waits_ > kForTheFirst;
	if (!Pressure::Short(now)) waits_ = 0;
	return false;
}

void LackOfMemory::Look(const SystemMemory& now, double at) {
	if (Pressure::BelowMargin(now.available)) short_at_ = at;
	const bool known = now.stalled_ms >= 0 && stalled_ms_ >= 0; // (else, at the first look or with a kernel that does not say it, the dip has to do)
	if (!known || now.stalled_ms - stalled_ms_ >= std::max(kLeastMs, (at - looked_at_) * 1e3 * kShare)) stalled_at_ = at;
	looked_at_  = at;
	stalled_ms_ = now.stalled_ms;
}

} // namespace Picture::Memory
