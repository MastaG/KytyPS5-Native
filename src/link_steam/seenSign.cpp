#include "link_steam/seenSign.h"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace Libs::LinkSteam {

bool SeenSign::By(const std::string& device) {
	End();
	if (m_file.empty()) {
		return true;
	}
	const std::string text = (device.empty() ? "-" : device) + "\n";
	m_fd                   = open(m_file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
	if (m_fd >= 0 && flock(m_fd, LOCK_EX) == 0 && ftruncate(m_fd, 0) == 0 && write(m_fd, text.data(), text.size()) == static_cast<ssize_t>(text.size())) { // (who looks has the lock for a moment only)
		return true;
	}
	End();
	return false;
}

void SeenSign::End() {
	if (m_fd >= 0) {
		(void)unlink(m_file.c_str());
		close(m_fd);
		m_fd = -1;
	}
}

} // namespace Libs::LinkSteam
