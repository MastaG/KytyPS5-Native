#include "graphics/picture/framegen/dumpNumber.h"

#include <cerrno>

#include <fcntl.h>
#include <unistd.h>

namespace Picture::FrameGen {

int ClaimDumpNumber(const std::string& dir, std::string (*name)(int n)) {
	for (int n = 0;; n++) {
		const int fd = ::open((dir + "/" + name(n)).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd >= 0) {
			::close(fd);
			return n;
		}
		if (errno != EEXIST) return -1;
	}
}

} // namespace Picture::FrameGen
