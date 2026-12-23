#include "graphics/native_gpu/frameLedgerHooks.h"

#include "graphics/picture/base/base.h"

namespace Picture {

FrameLedgerShadow& LedgerShadow() {
	static auto* const shadow = new FrameLedgerShadow; // (never freed: the detached threads that call it run until the process ends)
	return *shadow;
}
Shown LedgerCompare(uint64_t request, uint64_t buffer, uint64_t today) {
	char  line[1536];
	Shown shown;
	if (LedgerShadow().Compare(request, buffer, today, line, sizeof(line), &shown)) LogJson("%s", line);
	return shown;
}

} // namespace Picture
