// For a build without KytyLink's library or without PipeWire's headers (CMakeLists.txt, link_steam).
#include "link_steam/steamProgram.h"

#include <cstdio>

namespace Libs::LinkSteam {

bool IsInThisBuild() {
	return false;
}

bool IsSteamInFront() {
	return false;
}

int Main() {
	std::fprintf(stderr, "KytyLink: this build of Kyty was made without the entry \"Steam\"\n");
	return 1;
}

} // namespace Libs::LinkSteam
