#include "graphics/picture/upscale/qssr/lookByItself.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>

#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/childLauncher.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/qssr/check.h"

namespace Picture::Upscale::Qssr {
namespace {
constexpr long kRoomMiB = 2048; // that has to be free: it takes three times a context (at most 170 MiB) for a short while, beside a game that is loading

// What ends a process by its own doing; the others come from outside: the end of the game, a memory that ran out, a player.
bool ItsOwnFault(int signal) {
	return signal == SIGSEGV || signal == SIGBUS || signal == SIGILL || signal == SIGFPE || signal == SIGABRT || signal == SIGTRAP || signal == SIGSYS;
}

// Of the processor, by all threads of a process that has not been waited for yet. None: nobody knows.
std::optional<long> ProcessorMs(int pid) {
	std::string stat;
	std::getline(std::ifstream("/proc/" + std::to_string(pid) + "/stat"), stat);
	const size_t  name_ends = stat.rfind(')');
	unsigned long user = 0, kernel = 0;
	if (name_ends == std::string::npos || std::sscanf(stat.c_str() + name_ends, ") %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &user, &kernel) != 2) return std::nullopt;
	return static_cast<long>((user + kernel) * 1000 / static_cast<unsigned long>(sysconf(_SC_CLK_TCK)));
}

std::string Written(int fd) { // its end, where the reason stands
	constexpr off_t kMost = 64 * 1024;
	struct stat     is {};
	if (fstat(fd, &is) != 0) return "";
	std::string   text(static_cast<size_t>(std::min(is.st_size, kMost)), '\0');
	const ssize_t got = pread(fd, text.data(), text.size(), is.st_size - static_cast<off_t>(text.size()));
	text.resize(static_cast<size_t>(std::max<ssize_t>(got, 0)));
	return text;
}
} // namespace

std::string LookByItself(const Store& store, const std::string& kyty, long available_mib, const std::function<LookEnd()>& run) {
	const auto say = [](const char* step, const std::string& why, double ms, const Loaded& now) {
		LogJson("{\"event\":\"qssr_look\",\"step\":\"%s\",\"why\":\"%s\",\"ms\":%.0f,\"dispatch\":%d,\"own_resizing\":%d}", step, why.c_str(), ms,
		        now.dispatch_rule == kDispatchRule ? 1 : 0, now.resize_rule == kResizeRule ? 1 : 0);
	};
	const Loaded before = store.Load();
	if (!before.library || (before.dispatch_rule == kDispatchRule && before.resize_rule == kResizeRule)) return ""; // (as nearly always)
	if (available_mib < kRoomMiB) return say("put off", "there is too little memory now", 0, before), ""; // (no try: the next start of a game asks again)
	const std::string checksum = before.library->build.checksum; // (after a no to an untested copy another one is the best)
	std::string error;
	const auto  look = store.BeginLook(kyty, &error);
	if (look == Store::Look::Unknown) say("failed", error, 0, {});
	if (look != Store::Look::Yes) return error;
	const double began = MonoSec();
	LookEnd      end   = run();
	const double ms    = (MonoSec() - began) * 1e3;
	const Loaded after = store.Load(checksum);
	if (after.looked == kyty && !end.failed) { // (a no is an answer, and names what it found too)
		if (after.dispatch_rule != kDispatchRule) (void)store.KeepWhy(checksum, kyty, end.why.empty() ? "its commands are not as Kyty needs them" : end.why);
		end.why.clear();
	} else if (end.why.empty()) {
		end.why = "it ended without an answer";
	}
	if (end.failed) error = store.LookFailed(checksum, kyty, end.why);
	say(end.why.empty() ? "done" : "failed", error.empty() ? end.why : end.why + "; it could not be counted: " + error, ms, store.Load(checksum));
	return end.why;
}
std::string LookAtEach(const Store& store, const std::string& kyty, const std::function<long()>& available_mib, const std::function<LookEnd()>& run) {
	const auto best = [&store] {
		const Loaded copy = store.Load();
		return copy.library ? copy.library->build.checksum : std::string();
	};
	std::string why, last;
	for (size_t i = 0; i < kMostCopies; i++) {
		const std::string now = best();
		if (now == last) break; // (it has its yes, or waits for another start)
		last = now;
		why  = LookByItself(store, kyty, available_mib(), run);
	}
	return why;
}

std::vector<std::string> LookEnvironment(std::vector<std::string> of) {
	static constexpr std::string_view kKept[] = {"HOME", "PATH", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "TMPDIR", "LD_LIBRARY_PATH", "LANG", "LC_ALL"};
	std::erase_if(of, [](const std::string& entry) {
		const auto name = std::string_view(entry).substr(0, entry.find('='));
		return !name.starts_with("KYTY_QSSR_") && name != "KYTY_QSSR" && std::ranges::find(kKept, name) == std::end(kKept);
	});
	return of;
}

LookEnd LookInAnotherProcess(const std::string& program, LookTime time) {
	namespace Launcher = Common::ChildLauncher;
	const OwnedFd     written(memfd_create("kyty-qssr-look", MFD_CLOEXEC));
	if (!written) return {std::string("there is no place for what it writes: ") + std::strerror(errno)};
	Launcher::Request request;
	request.program      = program;
	request.args         = {request.program, "--qssr-check", kMissingOnly};
	request.env          = LookEnvironment(Launcher::Environment());
	request.log          = "/dev/null";
	request.fd           = written.Get(); // (the answer is in the store; why there is none only here)
	request.fd_as        = STDOUT_FILENO;
	request.ends_with_us = true;
	Launcher::Child child;
	if (const int code = Launcher::Spawn(request, &child); code != 0) return {std::string("its process could not be started: ") + std::strerror(code)};
	int status = 0;
	if (!Launcher::Exited(child, time.most_ms, &status)) {
		const auto own_ms = ProcessorMs(child.pid); // (before its end: its number is its own until then)
		(void)Launcher::Kill(child, 2000);
		if (!own_ms) return {"it did not end in time"};
		return {"it did not end in " + std::to_string(time.most_ms / 1000) + " s, with " + std::to_string(*own_ms / 1000) + " s of the processor", *own_ms >= time.own_ms};
	}
	if (status == -1) return {"nobody knows how its process ended"};
	if (!WIFSIGNALED(status)) return {WhyNoAnswer(Written(written.Get()))};
	const int signal = WTERMSIG(status);
	return ItsOwnFault(signal) ? LookEnd {"it crashed (signal " + std::to_string(signal) + ")", true} : LookEnd {"its process was ended by signal " + std::to_string(signal)};
}

void BecomeTheLook() {
	(void)prctl(PR_SET_NAME, "kyty-qssr-look");
	(void)setpriority(PRIO_PROCESS, 0, 19);
	if (std::FILE* const file = std::fopen("/proc/self/oom_score_adj", "w"); file != nullptr) {
		(void)std::fputs("1000", file);
		(void)std::fclose(file);
	}
}

} // namespace Picture::Upscale::Qssr
