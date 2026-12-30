#include "graphics/picture/upscale/fsr31/connection.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>
#include <sys/uio.h>

#include "graphics/picture/base/base.h"

namespace Picture::Upscale::Fsr31 {

// The bytes that came; 0: Kyty has closed its end.
ptrdiff_t Connection::Receive(void* message, size_t bytes) {
	ssize_t got;
	do {
		got = recv(socket_.Get(), message, bytes, 0);
	} while (got < 0 && errno == EINTR);
	return got;
}

std::optional<Wire::WireLayout> Connection::TakeLayout() {
	Wire::WireLayout layout {};
	const ptrdiff_t  got = Receive(&layout, sizeof(layout));
	if (got == static_cast<ptrdiff_t>(sizeof(layout)) && layout.magic == Wire::kLayoutMagic && layout.count == Wire::kRegions) return layout;
	LogJson("{\"event\":\"fsr3_error\",\"what\":\"layout\",\"got\":%td}", got);
	return std::nullopt;
}

std::optional<Wire::WireFrame> Connection::TakeFrame() {
	Wire::WireFrame frame {};
	const ptrdiff_t got = Receive(&frame, sizeof(frame));
	if (got == static_cast<ptrdiff_t>(sizeof(frame)) && frame.magic == Wire::kFrameMagic) return frame;
	if (got != 0) LogJson("{\"event\":\"fsr3_error\",\"what\":\"frame message\",\"got\":%td}", got);
	return std::nullopt;
}

bool Connection::AnswerLayout(Wire::Status status, const ImageFiles& images) {
	Wire::WireLayoutReply reply {};
	reply.magic  = Wire::kLayoutMagic;
	reply.status = status;
	std::copy(images.bytes.begin(), images.bytes.end(), reply.size);

	int fds[Wire::kRegions];
	for (size_t i = 0; i < images.file.size(); i++) fds[i] = images.file[i].Get();
	iovec io {&reply, sizeof(reply)};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(fds))] {};
	msghdr m {};
	m.msg_iov    = &io;
	m.msg_iovlen = 1;
	if (status == Wire::kStatusOk) {
		m.msg_control    = control;
		m.msg_controllen = sizeof(control);
		cmsghdr* c       = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(fds));
		std::memcpy(CMSG_DATA(c), fds, sizeof(fds));
	}
	ssize_t sent;
	do {
		sent = sendmsg(socket_.Get(), &m, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	return sent == static_cast<ssize_t>(sizeof(reply));
}

bool Connection::Closed() const {
	pollfd kyty {socket_.Get(), 0, 0};
	return poll(&kyty, 1, 0) == 1; // (a hang-up is told unasked)
}

bool Connection::Answer(const Wire::WireDone& done) {
	ssize_t sent;
	do {
		sent = send(socket_.Get(), &done, sizeof(done), MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	return sent == static_cast<ssize_t>(sizeof(done));
}

} // namespace Picture::Upscale::Fsr31
