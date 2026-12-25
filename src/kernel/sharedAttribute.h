#ifndef EMULATOR_SRC_KERNEL_SHAREDATTRIBUTE_H_
#define EMULATOR_SRC_KERNEL_SHAREDATTRIBUTE_H_

#include "common/liveFlags.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace Libs::LibKernel {

// Attribute bit 0x100 of an event flag or a semaphore: other processes may open the object by its name. A PS5 takes it
// (measured on a console, firmware 13.60, by AnyPS5; read in Project Ariel's notes). There is one guest process here, so
// the object is made as any other and the bit is only noted, once per kind.
constexpr uint32_t ATTRIBUTE_SHARED = 0x100;

// The attributes without that bit. KYTY_SYNC_SHARED=0 leaves it in, and the caller refuses it as an unknown one.
inline uint32_t TakeSharedAttribute(uint32_t attr, const char* kind, const char* name) {
	if ((attr & ATTRIBUTE_SHARED) == 0) {
		return attr;
	}
	static const bool on = [] {
		const char* v = std::getenv("KYTY_SYNC_SHARED");
		return v == nullptr || std::atoi(v) != 0;
	}();
	char line[200];
	std::snprintf(line, sizeof(line), "[kernel] %s '%.64s' asks to be shared between processes (attribute 0x%x): %s", kind, name, attr,
	              on ? "made for this process" : "refused (KYTY_SYNC_SHARED=0)");
	Common::Live::StatOnce(kind, line);
	return on ? attr & ~ATTRIBUTE_SHARED : attr;
}

} // namespace Libs::LibKernel

#endif // EMULATOR_SRC_KERNEL_SHAREDATTRIBUTE_H_
