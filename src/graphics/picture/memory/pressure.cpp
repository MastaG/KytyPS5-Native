#include "graphics/picture/memory/pressure.h"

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

} // namespace Picture::Memory
