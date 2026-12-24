// An upscaler's server without an upscaler: the other end of the socket, in the hands of a test.
#pragma once
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/wire.h"
#include "picture/check.h"

#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

namespace PictureTests {
namespace Wire = Picture::Upscale::Wire;
using Picture::OwnedFd;

class FakeServer {
public:
	// Kyty's end is handed out once; this one is the test's. A message waits in the socket until the other side reads it: an answer can be sent
	// before the question.
	FakeServer() {
		int ends[2];
		CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) == 0);
		kyty = OwnedFd(ends[0]);
		own  = OwnedFd(ends[1]);
	}
	explicit FakeServer(OwnedFd end): own(std::move(end)) {}

	template <class T>
	void Send(const T& message, size_t bytes = sizeof(T)) {
		CHECK(send(own.Get(), &message, bytes, MSG_NOSIGNAL) == static_cast<ssize_t>(bytes));
	}
	// The next message, which has to be there and of this kind.
	template <class T>
	T Take(OwnedFd* file = nullptr, int flags = MSG_DONTWAIT) {
		T       message {};
		char    longer[sizeof(T) + 1];
		iovec   io {longer, sizeof(longer)};
		msghdr  m {};
		alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] {};
		m.msg_iov        = &io;
		m.msg_iovlen     = 1;
		m.msg_control    = control;
		m.msg_controllen = sizeof(control);
		CHECK(recvmsg(own.Get(), &m, flags | MSG_CMSG_CLOEXEC) == static_cast<ssize_t>(sizeof(T)));
		std::memcpy(static_cast<void*>(&message), longer, sizeof(T));
		if (const cmsghdr* c = CMSG_FIRSTHDR(&m); c != nullptr) {
			int fd = -1;
			std::memcpy(&fd, CMSG_DATA(c), sizeof(fd));
			OwnedFd got(fd);
			CHECK(file != nullptr);
			*file = std::move(got);
		}
		return message;
	}
	[[nodiscard]] bool Nothing() const { // no message is waiting
		char byte;
		return recv(own.Get(), &byte, 1, MSG_PEEK | MSG_DONTWAIT) < 0;
	}

	void TakeAll() {
		char message[sizeof(Wire::WireLayout)];
		while (recv(own.Get(), message, sizeof(message), MSG_DONTWAIT) > 0) {}
	}

	static Wire::WireLayoutReply Accepts(uint32_t runs = Wire::kRunsVulkan, const char* why = "") {
		Wire::WireLayoutReply r {};
		r.magic = Wire::kLayoutMagic;
		for (uint32_t i = 0; i < Wire::kRegions; i++) r.size[i] = 0x1000u * (i + 1u);
		r.runs_magic = Wire::kRunsMagic;
		r.runs       = runs;
		std::strncpy(r.why, why, sizeof(r.why));
		return r;
	}
	void Reply(const Wire::WireLayoutReply& reply, size_t bytes = sizeof(Wire::WireLayoutReply), int files = Wire::kRegions) {
		std::vector<int> fd(static_cast<size_t>(files));
		for (int& f: fd) f = memfd_create("picture-test-image", MFD_CLOEXEC);
		iovec  io {const_cast<Wire::WireLayoutReply*>(&reply), bytes};
		msghdr m {};
		alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 8)] {};
		m.msg_iov    = &io;
		m.msg_iovlen = 1;
		if (files != 0) {
			m.msg_control    = control;
			m.msg_controllen = CMSG_SPACE(sizeof(int) * fd.size());
			cmsghdr* c       = CMSG_FIRSTHDR(&m);
			c->cmsg_level    = SOL_SOCKET;
			c->cmsg_type     = SCM_RIGHTS;
			c->cmsg_len      = CMSG_LEN(sizeof(int) * fd.size());
			std::memcpy(CMSG_DATA(c), fd.data(), sizeof(int) * fd.size());
		}
		CHECK(sendmsg(own.Get(), &m, MSG_NOSIGNAL) == static_cast<ssize_t>(bytes));
		for (const int f: fd) close(f);
	}
	void Done(uint64_t id, int32_t status = 0, float gpu_ms = 2.0f) { Send(Wire::WireDone {Wire::kDoneMagic, status, id, gpu_ms + 1.0f, gpu_ms, 0.5f, 0}); }
	void Note(uint64_t id, int32_t status = 0) { Send(Wire::WireSubmitted {Wire::kSubmittedMagic, status, id}); }

	OwnedFd kyty, own;
};

// Six images that differ in everything.
inline Picture::Upscale::ImageLayout SomeLayout() {
	Picture::Upscale::ImageLayout l;
	for (uint32_t i = 0; i < Wire::kRegions; i++) l.plane[i] = {.offset = 0x10000u * i, .bytes = 0x800u, .w = 100 + i, .h = 50 + i, .bpp = 1 + i, .pitch = 128 + i, .format = 20 + i};
	l.bytes = 0x123456;
	return l;
}

// The files this process has open.
int OpenFiles();

} // namespace PictureTests
