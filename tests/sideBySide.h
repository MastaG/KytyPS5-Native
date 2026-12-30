#ifndef EMULATOR_TESTS_SIDEBYSIDE_H_
#define EMULATOR_TESTS_SIDEBYSIDE_H_

// The cases of a test that mostly wait (for a time limit, for another process, for a picture's turn): each in a process of its own, so that they wait side by side.
//   without a word   all of them. What each has said comes in one piece, with its time, and the last line has their number
//   <name>           that one, in this process: for a debugger
//   list             their names
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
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
			auto& one   = ones[next];
			one.said    = std::tmpfile();
			one.from    = Seconds();
			one.process = one.said != nullptr ? fork() : -1;
			if (one.process == 0) {
				(void)prctl(PR_SET_PDEATHSIG, SIGKILL); // (the build script ends a test that takes too long)
				(void)dup2(fileno(one.said), STDOUT_FILENO);
				(void)dup2(fileno(one.said), STDERR_FILENO);
				execl("/proc/self/exe", program_invocation_name, cases[next].name, nullptr);
				_exit(127);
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
		std::printf("%s %s, %.1f s\n", its == 0 ? "ok  " : "FAIL", cases[static_cast<size_t>(it - ones.begin())].name, Seconds() - it->from);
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
