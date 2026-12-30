#include "link_service/program.h"

#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <iterator>
#include <poll.h>
#include <spawn.h>
#include <sstream>
#include <string_view>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Libs::LinkService {

namespace {

constexpr size_t MOST_SAID = 65536;

// /proc/<process>/stat behind the name, which can have anything in it.
bool ReadStat(int process, std::vector<std::string>& fields) {
	const int fd = open(("/proc/" + std::to_string(process) + "/stat").c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	std::array<char, 2048> all; // (it comes in one piece)
	const ssize_t          got = read(fd, all.data(), all.size());
	close(fd);
	if (got <= 0) { // (it went after the file was opened. An std::ifstream's buffer throws then)
		return false;
	}
	const std::string_view text(all.data(), static_cast<size_t>(got));
	const auto             name = text.rfind(')');
	if (name == std::string_view::npos) {
		return false;
	}
	std::istringstream rest(std::string(text.substr(name + 1)));
	fields.assign(std::istream_iterator<std::string>(rest), {});
	return fields.size() > 19;
}

} // namespace

int RunProgram(const std::vector<std::string>& words, int most_ms, std::string* out) {
	int said[2] {-1, -1};
	if (words.empty() || pipe2(said, O_CLOEXEC) != 0) {
		return -1;
	}
	std::vector<char*> argv;
	for (const auto& word: words) {
		argv.push_back(const_cast<char*>(word.c_str()));
	}
	argv.push_back(nullptr);
	posix_spawn_file_actions_t files;
	posix_spawnattr_t          how;
	sigset_t                   none;
	sigemptyset(&none);
	posix_spawn_file_actions_init(&files);
	posix_spawnattr_init(&how);
	posix_spawnattr_setsigmask(&how, &none); // (the service has some of them blocked: signalfd)
	posix_spawnattr_setflags(&how, POSIX_SPAWN_SETSIGMASK);
	posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&files, said[1], 1);
	pid_t     child  = -1;
	const int failed = posix_spawnp(&child, argv[0], &files, &how, argv.data(), environ);
	posix_spawn_file_actions_destroy(&files);
	posix_spawnattr_destroy(&how);
	close(said[1]);
	if (failed != 0) {
		close(said[0]);
		return -1;
	}
	const auto             until = KytyLink::NowUs() + static_cast<uint64_t>(most_ms) * 1000;
	std::array<char, 4096> some;
	int                    status = 0;
	bool                   open = true, ended = false;
	while (!ended) { // (its output may stay open longer than it, by what it has started)
		pollfd wait {said[0], POLLIN, 0};
		(void)poll(open ? &wait : nullptr, open ? 1 : 0, 20);
		if (open && wait.revents != 0) {
			const ssize_t got = read(said[0], some.data(), some.size());
			open              = got > 0 || (got < 0 && errno == EINTR);
			if (got > 0 && out != nullptr && out->size() < MOST_SAID) {
				out->append(some.data(), static_cast<size_t>(got));
			}
		}
		ended = waitpid(child, &status, WNOHANG) == child;
		if (!ended && KytyLink::NowUs() > until) {
			(void)kill(child, SIGKILL);
			(void)waitpid(child, &status, 0);
			close(said[0]);
			return -1;
		}
	}
	(void)fcntl(said[0], F_SETFL, O_NONBLOCK);
	for (ssize_t got = 1; open && (got = read(said[0], some.data(), some.size())) > 0;) {
		if (out != nullptr && out->size() < MOST_SAID) {
			out->append(some.data(), static_cast<size_t>(got));
		}
	}
	close(said[0]);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

uint64_t BeganAt(int process) {
	std::vector<std::string> fields;
	if (process <= 0 || !ReadStat(process, fields) || fields[0] == "Z" || fields[0] == "X") {
		return 0;
	}
	uint64_t began = 0;
	(void)std::from_chars(fields[19].data(), fields[19].data() + fields[19].size(), began);
	return began;
}

std::vector<int> ChildrenOf(int process) {
	std::vector<int> all;
	std::error_code  error;
	if (process <= 0) { // (0 is the parent of the system's first process)
		return all;
	}
	for (std::filesystem::directory_iterator it("/proc", error), end; !error && it != end; it.increment(error)) {
		const auto name   = it->path().filename().string();
		int        number = 0;
		if (const auto [last, wrong] = std::from_chars(name.data(), name.data() + name.size(), number); wrong != std::errc {} || last != name.data() + name.size()) {
			continue;
		}
		std::vector<std::string> fields;
		if (ReadStat(number, fields) && fields[1] == std::to_string(process) && fields[0] != "Z") {
			all.push_back(number);
		}
	}
	return all;
}

} // namespace Libs::LinkService
