#include "generators/standInProgram.h"

#include "common/childLauncher.h"
#include "generators/fakeVulkan.h"
#include "graphics/picture/framegen/mako/protocol.h"
#include "picture/check.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <thread>
#include <utility>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

namespace StandInProgram {
namespace {

using namespace Picture::FrameGen::Mako::Protocol;

constexpr int kPatienceMs = 5000;

Launched*         g_other = nullptr;
Behaviour         g_behaviour;
int               g_end_fd = -1; // an eventfd: End was called
std::thread       g_thread;
bool              g_killed = false;
std::atomic<uint64_t> g_on_gpu {0}; // the value of the frame of `slow_at`
std::future<bool> g_ended; // its value: whether Kyty waited for a slow one

class Program {
public:
	explicit Program(int control): m_control(control) {}

	bool Run() {
		while (m_control >= 0) {
			std::array<pollfd, 3> p {pollfd {m_control, POLLIN, 0}, pollfd {g_end_fd, POLLIN, 0}, pollfd {m_context, POLLIN, 0}};
			(void)poll(p.data(), p.size(), -1); // (a negative file is passed over)
			if (p[2].revents != 0) {
				OnContext();
			} else if (p[1].revents != 0) {
				Close(m_control);
			} else if (p[0].revents != 0) {
				OnControl();
			}
		}
		Close(m_context);
		return m_kyty_waited;
	}

private:
	static void Close(int& fd) {
		if (fd >= 0) close(fd);
		fd = -1;
	}
	static void Answer(int fd, const Reply& reply) { (void)send(fd, &reply, sizeof(reply), MSG_NOSIGNAL); }

	static Reply Refusal(const std::string& text) {
		Reply r;
		r.failed = 1;
		std::memcpy(r.text, text.c_str(), std::min(text.size() + 1, sizeof(r.text)));
		return r;
	}

	void OnControl() {
		Request request;
		alignas(cmsghdr) std::array<char, 256> space {};
		iovec  part {&request, sizeof(request)};
		msghdr message {};
		message.msg_iov        = &part;
		message.msg_iovlen     = 1;
		message.msg_control    = space.data();
		message.msg_controllen = space.size();
		if (recvmsg(m_control, &message, MSG_CMSG_CLOEXEC) != sizeof(request)) return Close(m_control); // Kyty has closed it: the program ends
		Reply reply;
		switch (request.op) {
			case Op::Hello:
				if (g_behaviour.mute == Mute::Hello) return;
				reply.first  = kVersion;
				reply.second = sizeof(Request);
				break;
			case Op::Devices: {
				Gpu gpu {};
				FakeVulkan::Uuids(gpu.device_uuid, gpu.driver_uuid);
				reply.first = 1;
				std::memcpy(reply.text, &gpu, sizeof(gpu));
				break;
			}
			case Op::Open: return OnOpen(message);
			default: CHECK(!"a request the program does not know");
		}
		Answer(m_control, reply);
	}

	void OnOpen(msghdr& message) {
		const cmsghdr* files = CMSG_FIRSTHDR(&message);
		CHECK(m_context < 0 && files != nullptr && files->cmsg_len == CMSG_LEN(5 * sizeof(int)));
		std::array<int, 5> fds {}; // the context's socket, inputs A and B, the timeline, the output
		std::memcpy(fds.data(), CMSG_DATA(files), sizeof(fds));
		for (size_t i = 1; i < fds.size(); i++) Close(fds[i]);
		m_context = fds[0];
		m_value   = 1;
		if (g_behaviour.mute == Mute::Open) return;
		Answer(m_context, g_behaviour.refuse_open.empty() ? Reply {} : Refusal(g_behaviour.refuse_open));
	}

	void OnContext() {
		Request request;
		if (recv(m_context, &request, sizeof(request), 0) != sizeof(request)) return CloseContext();
		m_requests++;
		CHECK(request.op == Op::Schedule);
		if (g_behaviour.mute == Mute::Frame) return;
		if (m_requests == g_behaviour.refuse_at) {
			if (g_behaviour.before_answer) g_behaviour.before_answer(m_requests, request.count == 0);
			return Answer(m_context, Refusal("no frame"));
		}
		if (m_requests == g_behaviour.end_at) {
			Close(m_control);
			if (!g_behaviour.then_answer) return;
			g_behaviour.then_answer();
			return Answer(m_context, {});
		}
		if (g_behaviour.before_answer) g_behaviour.before_answer(m_requests, request.count == 0);
		// The input's value was signalled with its submission; a generated frame has the next one.
		const uint64_t made = request.count != 0 && m_requests != g_behaviour.promises_at ? m_value + 1 : 0;
		m_value += request.count != 0 ? 2 : 1;
		const bool slow = m_requests == g_behaviour.slow_at;
		if (slow) g_on_gpu = made;
		if (made != 0 && !slow && !g_behaviour.before_signal) FakeVulkan::Signal(made);
		Answer(m_context, {});
		if (made == 0 || slow || !g_behaviour.before_signal) return;
		g_behaviour.before_signal(m_requests);
		FakeVulkan::Signal(made);
	}

	// Kyty sends no more. It may be waiting for this end, or have closed its own.
	void CloseContext() {
		if (g_behaviour.slow_to_close) {
			std::array<pollfd, 2> p {pollfd {m_context, 0, 0}, pollfd {g_end_fd, POLLIN, 0}}; // (POLLHUP alone: both ways are closed)
			m_kyty_waited = poll(p.data(), p.size(), kPatienceMs) == 0;
		}
		Close(m_context);
	}

	int      m_control, m_context = -1;
	int      m_requests    = 0;
	uint64_t m_value       = 1;
	bool     m_kyty_waited = false;
};

} // namespace

void Prepare(Behaviour behaviour) {
	CHECK(!g_thread.joinable());
	g_behaviour = std::move(behaviour);
	g_killed    = false;
	if (g_end_fd < 0) g_end_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	uint64_t old = 0;
	(void)!read(g_end_fd, &old, sizeof(old));
}

void Next(Launched* program) {
	g_other = program;
}

void Work() {
	FakeVulkan::Signal(g_on_gpu);
}

void End() {
	const uint64_t one = 1;
	CHECK(write(g_end_fd, &one, sizeof(one)) == sizeof(one));
}

bool Ended() {
	return !g_ended.valid() || g_ended.wait_for(std::chrono::milliseconds(kPatienceMs)) == std::future_status::ready;
}

bool Waited() {
	return g_ended.valid() && Ended() && g_ended.get();
}

bool Killed() {
	return g_killed;
}

void Leave() {
	CHECK(Ended());
	if (g_thread.joinable()) g_thread.join();
	g_ended = {};
}

} // namespace StandInProgram

// ---- What HostProcess calls of the child launcher
namespace Common::ChildLauncher {

std::vector<std::string> Environment() {
	return {};
}

int Spawn(const Request& request, Child* child) {
	*child                = {};
	if (StandInProgram::g_other != nullptr) {
		child->pid = 7;
		StandInProgram::g_other->Spawn();
		return 0;
	}
	child->pid            = StandInProgram::g_behaviour.in_front ? 1 : 0;
	const int          fd = dup(request.fd); // (the caller closes its own)
	std::promise<bool> ended;
	StandInProgram::g_ended  = ended.get_future();
	StandInProgram::g_thread = std::thread([fd, ended = std::move(ended)]() mutable { ended.set_value(StandInProgram::Program(fd).Run()); });
	return 0;
}

bool Exited(Child& child, int timeout_ms, int* /*wait_status*/) {
	CHECK(timeout_ms == 0); // nobody waits for it
	if (StandInProgram::g_other != nullptr && child.pid != 0) {
		if (!StandInProgram::g_other->Exited()) return false;
		child = {};
	}
	return child.pid == 0;  // (the first process of the real one ends at once)
}

bool Kill(Child& child, int /*timeout_ms*/) {
	child = {};
	if (StandInProgram::g_other != nullptr) return StandInProgram::g_other->Kill();
	StandInProgram::g_killed = true;
	return true;
}

} // namespace Common::ChildLauncher
