#include "graphics/picture/upscale/qssr/lookByItself.h"

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string_view>

#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include "common/childLauncher.h"
#include "graphics/picture/base/base.h"

namespace Picture::Upscale::Qssr {
namespace {
constexpr long kRoomMiB = 2048; // that has to be free: it takes three times a context (at most 170 MiB) for a short while, beside a game that is loading
constexpr int  kMostMs  = 120'000;

// What ends a process by its own doing; the others come from outside: the end of the game, a memory that ran out, a player.
bool ItsOwnFault(int signal) {
	return signal == SIGSEGV || signal == SIGBUS || signal == SIGILL || signal == SIGFPE || signal == SIGABRT || signal == SIGTRAP || signal == SIGSYS;
}
} // namespace

void LookByItself(const Store& store, const std::string& kyty, long available_mib, const std::function<LookEnd()>& run) {
	const auto say = [](const char* step, const std::string& why, double ms, const Loaded& now) {
		LogJson("{\"event\":\"qssr_look\",\"step\":\"%s\",\"why\":\"%s\",\"ms\":%.0f,\"dispatch\":%d,\"own_resizing\":%d}", step, why.c_str(), ms,
		        now.dispatch_rule == kDispatchRule ? 1 : 0, now.resize_rule == kResizeRule ? 1 : 0);
	};
	if (const Loaded now = store.Load(); !now.library || (now.dispatch_rule == kDispatchRule && now.resize_rule == kResizeRule)) return; // (as nearly always)
	else if (available_mib < kRoomMiB) return say("put off", "there is too little memory now", 0, now); // (no try: the next start of a game asks again)
	std::string error;
	const auto  look = store.BeginLook(kyty, &error);
	if (look == Store::Look::Unknown) say("failed", error, 0, {});
	if (look != Store::Look::Yes) return;
	const double began = MonoSec();
	LookEnd      end   = run();
	const double ms    = (MonoSec() - began) * 1e3;
	if (end.why.empty() && store.Load().looked != kyty) end = {"it ended without an answer", true};
	if (end.failed) error = store.LookFailed(kyty, end.why);
	say(end.why.empty() ? "done" : "failed", error.empty() ? end.why : end.why + "; it could not be counted: " + error, ms, store.Load());
}

std::vector<std::string> LookEnvironment(std::vector<std::string> of) {
	static constexpr std::string_view kKept[] = {"HOME", "PATH", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "TMPDIR", "LD_LIBRARY_PATH", "LANG", "LC_ALL"};
	std::erase_if(of, [](const std::string& entry) {
		const auto name = std::string_view(entry).substr(0, entry.find('='));
		return !name.starts_with("KYTY_QSSR_") && name != "KYTY_QSSR" && std::ranges::find(kKept, name) == std::end(kKept);
	});
	return of;
}

LookEnd LookInAnotherProcess(const std::string& program) {
	namespace Launcher = Common::ChildLauncher;
	Launcher::Request request;
	request.program      = program;
	request.args         = {request.program, "--qssr-check", kMissingOnly};
	request.env          = LookEnvironment(Launcher::Environment());
	request.log          = "/dev/null"; // (the answer is in the store)
	request.ends_with_us = true;
	Launcher::Child child;
	if (const int code = Launcher::Spawn(request, &child); code != 0) return {std::string("its process could not be started: ") + std::strerror(code)};
	int status = 0;
	if (!Launcher::Exited(child, kMostMs, &status)) {
		(void)Launcher::Kill(child, 2000);
		return {"it took more than two minutes", true};
	}
	if (status == -1) return {"nobody knows how its process ended"};
	if (!WIFSIGNALED(status)) return {}; // (a no is an answer)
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
