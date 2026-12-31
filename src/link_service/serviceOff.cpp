// For a build without KytyLink's library (CMakeLists.txt, KYTY_KYTYLINK).
#include "link_service/service.h"

#include <cstdio>

namespace Libs::LinkService {

int Main(uint64_t) {
	std::fprintf(stderr, "KytyLink: this build of Kyty was made without it\n");
	return 1;
}

} // namespace Libs::LinkService
