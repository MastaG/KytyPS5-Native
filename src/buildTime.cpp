// The build line the Home menu shows: version, commit and when this binary was built. Only kyty_emulator links this
// file; the test programs get gameMenu.cpp's weak default (an empty line), so a build's new time does not relink them.
#include "kytyBuildTime.h"
#include "kytyGitVersion.h"
#include "profileCounts.h"

#define KYTY_BUILD_LINE "v" KYTY_VERSION " \xc2\xb7 " KYTY_GIT_HASH " \xc2\xb7 built " KYTY_BUILD_TIME

const char* KytyBuildInfo() {
	return ProfileCounts::kCounts ? KYTY_PROFILE_COUNTS_MARK " \xc2\xb7 " KYTY_BUILD_LINE : KYTY_BUILD_LINE;
}
