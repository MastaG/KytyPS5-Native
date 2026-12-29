#include "common/childLauncher.h"
#include "common/gpuPriorityRight.h"

#include <cerrno>
#include <cstdio>

#if defined(__linux__)

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace Common::ChildLauncher {

namespace {

// One message each way (SOCK_SEQPACKET): the header, then `bytes` of strings, each ended by a zero: program, log, the
// arguments, the environment. A file for the child, and the pidfd in the answer, go as SCM_RIGHTS.
enum class Op : uint32_t { Spawn = 1, Reap = 2 };
struct Header {
	Op       op;
	uint32_t serial;      // of the request; its answer carries it, so a late answer is not taken for the next one's
	int64_t  deadline_ms; // NowMs: after this nobody waits for the answer
	int32_t  pid;
	uint32_t args, env, bytes;
	int32_t  fd_as;
	uint32_t ends_with_us;
};
struct Answer {
	uint32_t serial;
	int32_t error;  // an errno
	int32_t pid;    // Spawn
	int32_t ended;  // Reap: 1 when it has
	int32_t status; // Reap: waitpid's
};
constexpr size_t kMaxMessage   = 192 * 1024; // (below the socket's default send buffer, 208 KiB)
constexpr int    kAnswerMs     = 5000; // the emulator waits so long for an answer;
constexpr int    kMarginMs     = 500;  // the launcher starts nothing, and keeps nothing, later than this before that
constexpr int    kEndGraceMs   = 2000; // for the children to end by themselves once the emulator has gone

std::mutex g_mutex;
int        g_socket = -1;
uint32_t   g_serial = 0;

int64_t NowMs() { // (one clock for both processes)
	timespec t {};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// Sends `data` with at most one file; receives into `data`, *fd is the file that came with it or -1. Bytes, or -1.
ssize_t Send(int s, const void* data, size_t size, int fd) {
	iovec  io {const_cast<void*>(data), size};
	msghdr m {};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] {};
	m.msg_iov    = &io;
	m.msg_iovlen = 1;
	if (fd >= 0) {
		m.msg_control    = control;
		m.msg_controllen = sizeof(control);
		cmsghdr* c       = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(int));
		std::memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	ssize_t r;
	do {
		r = sendmsg(s, &m, MSG_NOSIGNAL);
	} while (r < 0 && errno == EINTR);
	return r;
}
ssize_t Receive(int s, void* data, size_t size, int* fd) {
	iovec  io {data, size};
	msghdr m {};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] {};
	m.msg_iov        = &io;
	m.msg_iovlen     = 1;
	m.msg_control    = control;
	m.msg_controllen = sizeof(control);
	*fd              = -1;
	ssize_t r;
	do {
		r = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
	} while (r < 0 && errno == EINTR);
	if (r >= 0) {
		if (const cmsghdr* c = CMSG_FIRSTHDR(&m); c != nullptr && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(int))) {
			std::memcpy(fd, CMSG_DATA(c), sizeof(int));
		}
		if ((m.msg_flags & MSG_TRUNC) != 0) {
			if (*fd >= 0) close(*fd);
			*fd   = -1;
			errno = EMSGSIZE;
			return -1;
		}
	}
	return r;
}

// ---- The launcher's side. One thread, no locks, nothing of the emulator but this file.
struct Running {
	pid_t pid;
	bool  ends_with_us;
	bool  given_up; // killed because its answer would have come too late: nobody asks for it again
};

int SpawnHere(const Header& h, char* strings, int fd, pid_t* pid) {
	std::vector<char*> all;
	for (char *p = strings, *end = strings + h.bytes; p < end; p += std::strlen(p) + 1) all.push_back(p);
	if (all.size() != 2u + h.args + h.env || h.args == 0) return EINVAL;
	char* const        program = all[0];
	char* const        log     = all[1];
	std::vector<char*> argv(all.begin() + 2, all.begin() + 2 + h.args), envp(all.begin() + 2 + h.args, all.end());
	argv.push_back(nullptr);
	envp.push_back(nullptr);
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t          attributes;
	posix_spawn_file_actions_init(&actions);
	posix_spawnattr_init(&attributes);
	int r = 0;
	if (log[0] != '\0') {
		r = posix_spawn_file_actions_addopen(&actions, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (r == 0) r = posix_spawn_file_actions_adddup2(&actions, 1, 2);
	}
	if (r == 0 && fd >= 0) r = posix_spawn_file_actions_adddup2(&actions, fd, h.fd_as);
	sigset_t none, all_signals;
	sigemptyset(&none);
	sigfillset(&all_signals);
	posix_spawnattr_setsigmask(&attributes, &none);
	posix_spawnattr_setsigdefault(&attributes, &all_signals);
	posix_spawnattr_setpgroup(&attributes, 0);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
	if (r == 0) r = posix_spawn(pid, program, &actions, &attributes, argv.data(), envp.data());
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attributes);
	return r;
}

// Ended, but still there for waitpid: so its number, which is its group's too, belongs to nobody else yet.
bool HasEnded(pid_t pid) {
	siginfo_t info {};
	return waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid;
}

[[noreturn]] void Serve(int s) {
	std::vector<Running> running;
	std::vector<char>    message(kMaxMessage + 1);
	for (;;) {
		int           fd = -1;
		const ssize_t n  = Receive(s, message.data(), kMaxMessage, &fd);
		if (n == 0 || (n < 0 && errno != EMSGSIZE)) break; // the emulator has gone
		std::erase_if(running, [](const Running& r) { return r.given_up && waitpid(r.pid, nullptr, WNOHANG) == r.pid; });
		Header h {};
		Answer a {};
		int    pidfd = -1;
		if (n < static_cast<ssize_t>(sizeof(h))) {
			a.error = EINVAL;
		} else {
			std::memcpy(&h, message.data(), sizeof(h));
			message[static_cast<size_t>(n)] = '\0';
			a.serial                        = h.serial;
			if (static_cast<size_t>(n) != sizeof(h) + h.bytes) {
				a.error = EINVAL;
			} else if (h.op == Op::Spawn && NowMs() > h.deadline_ms) {
				a.error = ETIMEDOUT;
			} else if (h.op == Op::Spawn) {
				pid_t pid = 0;
				a.error   = SpawnHere(h, message.data() + sizeof(h), fd, &pid);
				if (a.error == 0) {
					pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
					if (pidfd < 0) a.error = errno; // (without it the emulator could not see its end)
					if (a.error == 0 && NowMs() > h.deadline_ms) a.error = ETIMEDOUT;
					if (a.error != 0) kill(-pid, SIGKILL);
					running.push_back({pid, h.ends_with_us != 0, a.error != 0});
					a.pid = a.error == 0 ? pid : 0;
				}
			} else if (h.op == Op::Reap) {
				const auto it = std::find_if(running.begin(), running.end(), [&](const Running& r) { return r.pid == h.pid; });
				if (it == running.end()) {
					a.error = ECHILD;
				} else if (waitpid(it->pid, &a.status, WNOHANG) == it->pid) {
					a.ended = 1;
					running.erase(it);
				}
			} else {
				a.error = EINVAL;
			}
		}
		if (fd >= 0) close(fd);
		const bool sent = Send(s, &a, sizeof(a), a.error == 0 ? pidfd : -1) == static_cast<ssize_t>(sizeof(a));
		if (pidfd >= 0) close(pidfd);
		if (!sent) break;
	}
	close(s);
	// The emulator's output may be a pipe somebody reads to its end: not held open while waiting here.
	for (int i = 0; i < 3; i++) close(i);
	std::erase_if(running, [](const Running& r) { return !r.ends_with_us; });
	for (int waited = 0; waited < kEndGraceMs && !std::all_of(running.begin(), running.end(), [](const Running& r) { return HasEnded(r.pid); });
	     waited += 50) {
		usleep(50 * 1000);
	}
	for (const Running& r: running) kill(-r.pid, SIGKILL); // (what an ended child has left in its group too)
	_exit(0);
}

// Waits for the socket to be ready for `events` until `until` (NowMs). 0, or an errno.
int Ready(short events, int64_t until) {
	for (;;) {
		pollfd    p {g_socket, events, 0};
		const int r = poll(&p, 1, static_cast<int>(std::max<int64_t>(until - NowMs(), 0)));
		if (r > 0) return (p.revents & events) != 0 ? 0 : EPIPE;
		if (r == 0) return ETIMEDOUT;
		if (errno != EINTR) return errno;
	}
}

// The emulator's side: one request, one answer. `message` begins with a Header, whose serial and deadline are set here. Caller
// holds g_mutex. 0, or an errno.
int Ask(std::vector<char>& message, int fd, Answer* a, int* answer_fd) {
	*answer_fd = -1;
	if (g_socket < 0) return ESRCH;
	const int64_t until = NowMs() + kAnswerMs;
	Header        h {};
	std::memcpy(&h, message.data(), sizeof(h));
	h.serial      = ++g_serial;
	h.deadline_ms = until - kMarginMs;
	std::memcpy(message.data(), &h, sizeof(h));
	int why = Ready(POLLOUT, until);
	if (why == 0 && Send(g_socket, message.data(), message.size(), fd) != static_cast<ssize_t>(message.size())) why = errno;
	while (why == 0) {
		why = Ready(POLLIN, until);
		if (why != 0) break;
		const ssize_t n = Receive(g_socket, a, sizeof(*a), answer_fd);
		if (n == static_cast<ssize_t>(sizeof(*a)) && a->serial == h.serial) return 0;
		if (*answer_fd >= 0) close(*answer_fd);
		*answer_fd = -1;
		if (n != static_cast<ssize_t>(sizeof(*a))) why = n == 0 ? EPIPE : n < 0 ? errno : EPROTO;
		// (else the late answer to a request nobody waits for: the launcher has started nothing for it, or ended it)
	}
	if (why == ETIMEDOUT) {
		std::fprintf(stderr, "child launcher: no answer within %d ms\n", kAnswerMs);
	} else {
		std::fprintf(stderr, "child launcher: gone (%s): no more programs are started in this run\n", std::strerror(why));
		close(g_socket);
		g_socket = -1;
	}
	return why;
}

} // namespace

std::vector<std::string> Environment() {
	std::vector<std::string> out;
	for (char** e = environ; e != nullptr && *e != nullptr; e++) out.emplace_back(*e);
	return out;
}

void Start(int argc, char** argv) {
	std::lock_guard lock(g_mutex);
	if (g_socket >= 0) return;
	int sv[2] {-1, -1};
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
		std::fprintf(stderr, "child launcher: socketpair: %s\n", std::strerror(errno));
		return;
	}
	// Twice, and the middle process ends at once: the launcher is no child of the emulator, whose title may listen for SIGCHLD.
	const pid_t pid = fork();
	if (pid < 0) {
		std::fprintf(stderr, "child launcher: fork: %s\n", std::strerror(errno));
		close(sv[0]);
		close(sv[1]);
		return;
	}
	if (pid == 0) {
		if (const pid_t launcher = fork(); launcher != 0) _exit(launcher < 0 ? 1 : 0);
		prctl(PR_SET_NAME, "kyty-launch");
		GpuPriorityRight::Drop();
		// It ends when the emulator has gone, so that it can end the others: not by a signal to the emulator's group. And its
		// children must be there for waitpid, also when SIGCHLD came ignored.
		for (const int ignored: {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) std::signal(ignored, SIG_IGN);
		std::signal(SIGCHLD, SIG_DFL);
		if (argc > 0) { // (this process's copy: /proc/<pid>/cmdline)
			for (int i = argc - 1; i > 0; i--) std::memset(argv[i], 0, std::strlen(argv[i]));
			const size_t room = std::strlen(argv[0]);
			std::memset(argv[0], 0, room);
			std::strncpy(argv[0], "kyty-launch", room);
		}
		// Nothing the emulator was given stays open here (the run script's lock among it).
		if (sv[1] > 3) close_range(3, static_cast<unsigned>(sv[1]) - 1u, 0);
		close_range(static_cast<unsigned>(sv[1]) + 1u, ~0u, 0);
		Serve(sv[1]);
	}
	close(sv[1]);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
	}
	g_socket = sv[0]; // (a second fork that failed shows as "gone" at the first request)
}

int Spawn(const Request& request, Child* child) {
	*child = {};
	Header h {};
	h.op           = Op::Spawn;
	h.args         = static_cast<uint32_t>(request.args.size());
	h.env          = static_cast<uint32_t>(request.env.size());
	h.fd_as        = request.fd_as;
	h.ends_with_us = request.ends_with_us ? 1u : 0u;
	std::vector<char> message(sizeof(h));
	const auto        put = [&](const std::string& s) { message.insert(message.end(), s.c_str(), s.c_str() + s.size() + 1); };
	put(request.program);
	put(request.log);
	for (const auto& s: request.args) put(s);
	for (const auto& s: request.env) put(s);
	if (message.size() > kMaxMessage) return E2BIG;
	h.bytes = static_cast<uint32_t>(message.size() - sizeof(h));
	std::memcpy(message.data(), &h, sizeof(h));
	std::lock_guard lock(g_mutex);
	Answer          a {};
	int             pidfd = -1;
	if (const int r = Ask(message, request.fd, &a, &pidfd); r != 0) return r;
	if (a.error != 0) return a.error;
	*child = {a.pid, pidfd};
	return 0;
}

bool Exited(Child& child, int timeout_ms, int* wait_status) {
	if (wait_status != nullptr) *wait_status = -1;
	if (child.pid <= 0) return true;
	const int64_t until = NowMs() + timeout_ms;
	for (;;) {
		pollfd    p {child.exit_fd, POLLIN, 0};
		const int r = poll(&p, 1, static_cast<int>(std::max<int64_t>(until - NowMs(), 0)));
		if (r > 0) break;
		if (r == 0 || errno != EINTR) return false;
	}
	// It has ended (the pidfd is the kernel's word); its status, and the end of its number, from the launcher.
	Header h {};
	h.op  = Op::Reap;
	h.pid = child.pid;
	std::vector<char> message(sizeof(h));
	std::memcpy(message.data(), &h, sizeof(h));
	{
		std::lock_guard lock(g_mutex);
		Answer          a {};
		int             none = -1;
		if (Ask(message, -1, &a, &none) == 0 && a.error == 0 && a.ended != 0 && wait_status != nullptr) *wait_status = a.status;
	}
	close(child.exit_fd);
	child = {};
	return true;
}

void SignalGroup(const Child& child, int signal) {
	if (child.pid > 0) kill(-child.pid, signal);
}

bool Kill(Child& child, int timeout_ms) {
	SignalGroup(child, SIGKILL);
	if (Exited(child, timeout_ms)) return true;
	std::fprintf(stderr, "child launcher: process %d does not end after SIGKILL\n", child.pid);
	close(child.exit_fd);
	child = {};
	return false;
}

} // namespace Common::ChildLauncher

#else

namespace Common::ChildLauncher {

std::vector<std::string> Environment() {
	return {};
}
void Start(int, char**) {}
int  Spawn(const Request&, Child*) {
	return ENOSYS;
}
bool Exited(Child&, int, int*) {
	return true;
}
void SignalGroup(const Child&, int) {}
bool Kill(Child&, int) {
	return true;
}

} // namespace Common::ChildLauncher

#endif
