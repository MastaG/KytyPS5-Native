#ifndef EMULATOR_TESTS_SIDEBYSIDE_H_
#define EMULATOR_TESTS_SIDEBYSIDE_H_

// The cases of a test that mostly wait (for a time limit, for another process, for a picture's turn): each in a process of its own, so that they wait side by side.
//   without a word   all of them. Each is named when it starts, what it has said comes in one piece, with its time, and the last line has their number. One that takes too long has failed;
//                    and whatever a case has started ends with it
//   <name>           that one, in this process: for a debugger
//   list             their names
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace SideBySide {

template <typename Run>
struct Case {
	const char* name;
	Run         run;
};

inline double Seconds() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The longest case takes 20 s, and some 100 s on a host with much else to do; the build script gives the whole program 600 s, and then it is too late to say which one hung.
inline constexpr double LIMIT_S   = 240;
inline constexpr int    TOO_LONG = 124; // as `timeout` has it

// Ends all that this process has started, and what comes to it when their parents go (PR_SET_CHILD_SUBREAPER), in whichever process group or session.
inline void EndChildren() {
	char list[64];
	std::snprintf(list, sizeof(list), "/proc/self/task/%d/children", static_cast<int>(getpid()));
	for (;;) {
		std::FILE* const file = std::fopen(list, "r");
		if (file == nullptr) {
			return; // (a kernel without the list)
		}
		for (int child = 0; std::fscanf(file, "%d", &child) == 1;) {
			(void)kill(child, SIGKILL);
		}
		std::fclose(file);
		if (waitpid(-1, nullptr, 0) < 0 && errno == ECHILD) {
			return;
		}
	}
}

// Between All and one case, in a process of its own: starts it by this program, waits for it at most for as long as it may take, and leaves nothing of it behind. What the case ended with, 128
// and the signal that ended it, or TOO_LONG.
[[noreturn]] inline void Keep(const char* name, pid_t all) {
	sigset_t wakes, before;
	sigemptyset(&wakes);
	sigaddset(&wakes, SIGCHLD);
	sigaddset(&wakes, SIGTERM);
	(void)sigprocmask(SIG_BLOCK, &wakes, &before);
	(void)prctl(PR_SET_CHILD_SUBREAPER, 1);
	(void)prctl(PR_SET_PDEATHSIG, SIGTERM); // (the build script ends a test that takes too long)
	if (getppid() != all) {
		_exit(127);
	}
	const double from = Seconds();
	const pid_t  self = getpid(), its = fork();
	if (its == 0) {
		(void)prctl(PR_SET_PDEATHSIG, SIGKILL);
		(void)sigprocmask(SIG_SETMASK, &before, nullptr);
		if (getppid() == self) {
			execl("/proc/self/exe", program_invocation_name, name, nullptr);
		}
		_exit(127);
	}
	int code = its < 0 ? 127 : -1;
	while (code < 0) {
		int status = 0;
		for (pid_t gone = 0; (gone = waitpid(-1, &status, WNOHANG)) > 0;) { // (or one that came to it)
			if (gone == its) {
				code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
			}
		}
		const double left = LIMIT_S - (Seconds() - from);
		if (code >= 0 || left <= 0) {
			break;
		}
		const timespec wait {.tv_sec = static_cast<time_t>(left), .tv_nsec = static_cast<long>((left - static_cast<double>(static_cast<time_t>(left))) * 1e9)};
		if (sigtimedwait(&wakes, nullptr, &wait) == SIGTERM) {
			code = 128 + SIGTERM;
		}
	}
	EndChildren();
	_exit(code >= 0 ? code : TOO_LONG);
}

// All cases by this program once more for each, in their order: the longest go first. As many at a time as half of the processors that it may use, for some of them do not only wait, and
// measure how long something takes. What the program ends with: 0, or as the first one that failed.
template <typename Run, size_t N>
int All(std::span<const Case<Run>, N> cases) {
	const size_t most = std::max(std::thread::hardware_concurrency() / 2, 2u);
	struct One {
		pid_t      process = 0;
		std::FILE* said    = nullptr;
		double     from    = 0;
	};
	std::vector<One> ones(cases.size());
	size_t next = 0, over = 0, ok = 0;
	int    code = 0;
	std::fflush(stdout);
	while (over < cases.size()) {
		for (; next < cases.size() && next - over < most; next++) {
			std::printf("start %s\n", cases[next].name);
			std::fflush(stdout);
			const auto all = getpid();
			auto&      one = ones[next];
			one.said    = std::tmpfile();
			one.from    = Seconds();
			one.process = one.said != nullptr ? fork() : -1;
			if (one.process == 0) {
				(void)dup2(fileno(one.said), STDOUT_FILENO);
				(void)dup2(fileno(one.said), STDERR_FILENO);
				Keep(cases[next].name, all);
			}
			if (one.process < 0) {
				std::printf("%s: cannot be started\n", cases[next].name);
				std::exit(1);
			}
		}
		int        status = 0;
		const auto gone   = waitpid(-1, &status, 0);
		const auto it     = std::find_if(ones.begin(), ones.begin() + static_cast<ptrdiff_t>(next), [&](const One& one) { return one.process == gone; });
		if (gone <= 0 || it == ones.begin() + static_cast<ptrdiff_t>(next)) {
			continue;
		}
		over++;
		const int  its = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
		char       some[4096];
		std::rewind(it->said);
		for (size_t got = 0; (got = std::fread(some, 1, sizeof(some), it->said)) > 0;) {
			(void)std::fwrite(some, 1, got, stdout);
		}
		std::fclose(it->said);
		std::printf("%s %s, %s%.1f s\n", its == 0 ? "ok  " : "FAIL", cases[static_cast<size_t>(it - ones.begin())].name, its == TOO_LONG ? "took too long: " : "", Seconds() - it->from);
		std::fflush(stdout);
		ok += its == 0 ? 1 : 0;
		code = code != 0 ? code : its;
	}
	std::printf("%zu of %zu cases ok\n", ok, cases.size());
	return code;
}

// The one that this process is for, by the program's first word. Null: there is none, and `code` is what the program ends with.
template <typename Run, size_t N>
const Case<Run>* Mine(const char* word, std::span<const Case<Run>, N> cases, int& code) {
	const bool list = std::strcmp(word, "list") == 0;
	for (const auto& one: cases) {
		if (list) {
			std::printf("%s\n", one.name);
		} else if (std::strcmp(word, one.name) == 0) {
			(void)std::setvbuf(stdout, nullptr, _IOLBF, 0); // (what it has said is there when it is ended)
			return &one;
		}
	}
	if (!list) {
		std::printf("%s: there is no such case\n", word);
	}
	code = list ? 0 : 2;
	return nullptr;
}

} // namespace SideBySide

#endif // EMULATOR_TESTS_SIDEBYSIDE_H_
