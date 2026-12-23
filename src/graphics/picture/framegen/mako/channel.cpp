#include "graphics/picture/framegen/mako/channel.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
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

void Channel::SetReplyTimeout(int seconds) {
	const timeval limit {seconds, 0};
	(void)setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
}

bool Channel::Send(const Protocol::Request& request) {
	return send(m_fd, &request, sizeof(request), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(request));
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
	return sendmsg(m_fd, &message, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(request));
}

bool Channel::Receive(Protocol::Reply* reply) {
	ssize_t r = 0;
	do {
		r = recv(m_fd, reply, sizeof(*reply), 0);
	} while (r < 0 && errno == EINTR);
	return r >= static_cast<ssize_t>(Protocol::kReplyHeader);
}

bool Channel::Call(const Protocol::Request& request, Protocol::Reply* reply, std::string* why) {
	if (!Send(request) || !Receive(reply)) {
		*why = "mako-fg-host stopped responding";
		return false;
	}
	if (reply->failed != 0) {
		*why = Protocol::TextOf(*reply);
		return false;
	}
	return true;
}

bool Channel::Finish() {
	shutdown(m_fd, SHUT_WR);
	char    c = 0;
	ssize_t r = 0;
	do {
		r = recv(m_fd, &c, 1, 0);
	} while (r < 0 && errno == EINTR);
	return r >= 0;
}

} // namespace Picture::FrameGen::Mako
