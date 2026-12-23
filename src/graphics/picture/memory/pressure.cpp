#include "graphics/picture/memory/pressure.h"

namespace Picture::Memory {

bool Pressure::TooMuch(const SystemMemory& now) {
	if (now.available < 0) return false;
	short_ = now.available < kLowMiB || now.stall > kStall ? short_ + 1 : 0;
	if (short_ < kChecks && now.available >= kGoneMiB) return false;
	short_ = 0;
	return true;
}

} // namespace Picture::Memory
