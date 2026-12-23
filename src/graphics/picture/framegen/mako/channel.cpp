#include "graphics/picture/framegen/mako/channel.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Picture::FrameGen::Mako {

bool Channel::Open(int* theirs) {
	std::array<int, 2> pair {-1, -1};
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair.data()) != 0) return false;
	Close();
	m_fd    = pair[0];
	*theirs = pair[1];
	return true;
}

void Channel::Disconnect() {
	if (m_fd >= 0) (void)shutdown(m_fd, SHUT_RDWR);
}

void Channel::Close() {
	if (m_fd >= 0) close(m_fd);
	m_fd = -1;
}

bool Channel::Send(const Protocol::Request& request) {
	return send(m_fd, &request, sizeof(request), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(request));
}

bool Channel::SendWithFiles(const Protocol::Request& request, std::span<const int> files) {
	alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int) * kMaxFiles)> space {};
	const size_t bytes = sizeof(int) * std::min(files.size(), kMaxFiles);
	iovec        part {const_cast<Protocol::Request*>(&request), sizeof(request)}; // (sendmsg only reads it)
	msghdr       message {};
	message.msg_iov        = &part;
	message.msg_iovlen     = 1;
	message.msg_control    = space.data();
	message.msg_controllen = CMSG_SPACE(bytes);
	auto* item             = CMSG_FIRSTHDR(&message);
	item->cmsg_level       = SOL_SOCKET;
	item->cmsg_type        = SCM_RIGHTS;
	item->cmsg_len         = CMSG_LEN(bytes);
	std::memcpy(CMSG_DATA(item), files.data(), bytes);
	return sendmsg(m_fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(request));
}

Channel::Answer Channel::Receive(Protocol::Reply* reply, int wait_ms) {
	using namespace std::chrono;
	const auto until = steady_clock::now() + milliseconds(wait_ms);
	pollfd     p {m_fd, POLLIN, 0};
	for (;;) {
		const auto left = duration_cast<milliseconds>(until - steady_clock::now()).count();
		const int  n    = poll(&p, 1, static_cast<int>(std::max<int64_t>(left, 0)));
		if (n > 0) break;
		if (n == 0) return Answer::NotYet;
		if (errno != EINTR) return Answer::Gone;
	}
	return recv(m_fd, reply, sizeof(*reply), MSG_DONTWAIT) >= static_cast<ssize_t>(Protocol::kReplyHeader) ? Answer::There : Answer::Gone;
}

void Channel::StopSending() {
	(void)shutdown(m_fd, SHUT_WR);
}

bool Channel::TheirsIsClosed() {
	for (;;) {
		char          c = 0;
		const ssize_t r = recv(m_fd, &c, 1, MSG_DONTWAIT);
		if (r == 0) return true;
		if (r < 0 && errno != EINTR) return errno != EAGAIN;
	}
}

} // namespace Picture::FrameGen::Mako
