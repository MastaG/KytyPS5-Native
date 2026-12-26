#include "common/abi.h"
#include "common/logging/log.h"
#include "libs/libs.h"
#include "loader/symbolDatabase.h"

#include <cinttypes>
#include <cstdint>

// sceFlexContent: parts of a game the console downloads from the store while the game runs, by the name of a package
// and the numbers of its units, and mounts for it. Kyty has no store and a dump holds none of them, so every part is
// reported as not to be had. A title then goes on without it, as on a console that cannot download.
// PPSA01649 is the only title seen to use it. It asks for its optional online configuration; what is known here about
// the arguments and the error comes from how that title makes its calls and what it does with the results. The need
// for the library was reported by OverkillLabs3 (MastaG/KytyPS5-Native issue 69).

namespace Libs {

LIB_VERSION("FlexContent", 1, "FlexContent", 1, 0);

namespace FlexContent {

// The title gives a unit up at once on this error; on success without progress, or on one it does not know, it asks
// again until its time is up.
constexpr int FLEX_CONTENT_ERROR_NOT_AVAILABLE = static_cast<int>(0x81b60021u);

struct FlexContentProgress {
	uint64_t downloaded;
	uint64_t total;
	uint8_t  requested;
	uint8_t  reserved[7];
};
static_assert(sizeof(FlexContentProgress) == 24);

static void LogUnits(const char* package, const uint32_t* units, uint32_t count) {
	LOGF("\t package = %s\n", package != nullptr ? package : "(null)");
	for (uint32_t i = 0; units != nullptr && i < count && i < 16; i++) {
		LOGF("\t unit    = %" PRIu32 "\n", units[i]);
	}
}

static int32_t KYTY_SYSV_ABI FlexContentInitialize(const void* /*parameters*/) {
	PRINT_NAME();
	return 0;
}

static int32_t KYTY_SYSV_ABI FlexContentEnqueueDownload(const char* package, const uint32_t* units, uint32_t count,
                                                        const void* /*options*/) {
	PRINT_NAME();
	LogUnits(package, units, count);
	return FLEX_CONTENT_ERROR_NOT_AVAILABLE;
}

static int32_t KYTY_SYSV_ABI FlexContentPrioritizeDownload(const char* package, const uint32_t* units,
                                                           uint32_t count) {
	PRINT_NAME();
	LogUnits(package, units, count);
	return FLEX_CONTENT_ERROR_NOT_AVAILABLE;
}

static int32_t KYTY_SYSV_ABI FlexContentGetDownloadProgress(const char* package, const uint32_t* units, uint32_t count,
                                                            FlexContentProgress* progress) {
	PRINT_NAME();
	LogUnits(package, units, count);
	for (uint32_t i = 0; progress != nullptr && i < count; i++) {
		progress[i] = {};
	}
	return FLEX_CONTENT_ERROR_NOT_AVAILABLE;
}

static int32_t KYTY_SYSV_ABI FlexContentMount(const char* package, void* /*mount_point*/) {
	PRINT_NAME();
	LogUnits(package, nullptr, 0);
	return FLEX_CONTENT_ERROR_NOT_AVAILABLE;
}

} // namespace FlexContent

LIB_DEFINE(InitFlexContent_1) {
	LIB_FUNC("Os9s+YM2BlQ", FlexContent::FlexContentInitialize);
	LIB_FUNC("7n4PI+iTKws", FlexContent::FlexContentEnqueueDownload);
	LIB_FUNC("bgXJD9PYROo", FlexContent::FlexContentPrioritizeDownload);
	LIB_FUNC("Rg3Je3XJrbw", FlexContent::FlexContentGetDownloadProgress);
	LIB_FUNC("UTIj2o+UE9w", FlexContent::FlexContentMount);
}

} // namespace Libs
