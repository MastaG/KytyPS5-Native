#include "link_steam/busySign.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace Libs::LinkSteam {

std::filesystem::path BusyFile(const std::filesystem::path& runtime) {
	return runtime / "kytylink.busy";
}

bool IsBusy(const std::filesystem::path& file) {
	const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) {
		return errno != ENOENT; // it is there and cannot be looked at: rather busy than beside a measurement
	}
	const bool held = flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
	close(fd);
	return held;
}

} // namespace Libs::LinkSteam
