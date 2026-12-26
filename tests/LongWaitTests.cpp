// LongWait (src/kernel/longWait.h): nothing with its switches off; with them on the same lines and the same wait table as ever. The switches are
// read once a process, so each case is a process of its own.
#include "kernel/longWait.h"

#include <functional>
#include <string>
#include <sys/wait.h>

using namespace Libs::LibKernel;

namespace {

int g_object = 0;

size_t Waits(WaitStateEntry* out) {
	uint64_t full = 0;
	return WaitState::Snapshot(out, 8, &full);
}

std::string Case(const char* name, const std::function<bool()>& body, bool* good) {
	int out[2];
	if (pipe(out) != 0) std::abort();
	std::fflush(nullptr);
	const pid_t child = fork();
	if (child == 0) {
		dup2(out[1], 2);
		const bool ok = body();
		std::fflush(nullptr);
		_exit(ok ? 0 : 1);
	}
	close(out[1]);
	std::string text;
	char        part[512];
	for (ssize_t n = 0; (n = read(out[0], part, sizeof(part))) > 0;) text.append(part, static_cast<size_t>(n));
	close(out[0]);
	int status = 0;
	waitpid(child, &status, 0);
	const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	std::printf("%s: %s\n", name, ok ? "passed" : "FAILED");
	*good = *good && ok;
	return text;
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

} // namespace

int main() {
	bool good = true;
	unsetenv("KYTY_LONG_WAITS");
	unsetenv("KYTY_NATIVE_GPU_WWATCH");
	unsetenv("KYTY_CMD_TRAP");
	unsetenv("KYTY_CMD_PROBE");

	const std::string off = Case("off", [] {
		WaitStateEntry e[8];
		LongWait::NoteSignal("signal", &g_object, nullptr);
		for (int i = 0; i < 3; i++) {
			LongWait wait("mutex_lock", &g_object, nullptr, 7);
			wait.SetWaitObject(&g_object);
			wait.SetDescribe([](const void*, char*, size_t) { std::abort(); return 0; }, nullptr);
			usleep(2000);
			if (Waits(e) != 0) return false;
		}
		return true;
	}, &good);
	good = good && off.empty();

	const std::string on = Case("KYTY_LONG_WAITS", [] {
		setenv("KYTY_LONG_WAITS", "5", 1);
		{ LongWait wait("short", &g_object, nullptr); }
		{
			LongWait wait("sema", &g_object, nullptr, 0x2a);
			LongWait::NoteSignal("post", &g_object, nullptr);
			usleep(8000);
		}
		{
			LongWait wait("equeue", nullptr, nullptr);
			wait.SetDescribe([](const void*, char* text, size_t size) { return std::snprintf(text, size, "three events"); }, nullptr);
			usleep(8000);
		}
		return true;
	}, &good);
	good = good && !Has(on, "short") && Has(on, "long wait: sema") && Has(on, "detail 0x2a signaled by") && Has(on, "long wait: equeue") && Has(on, "three events");

	const std::string watch = Case("KYTY_NATIVE_GPU_WWATCH", [] {
		setenv("KYTY_NATIVE_GPU_WWATCH", "1", 1);
		WaitStateEntry e[8];
		LongWait       outer("cond_wait", &g_object, nullptr, 1);
		if (Waits(e) != 1 || std::strcmp(e[0].v.kind, "cond_wait") != 0 || e[0].v.object != &g_object) return false;
		{
			int      other = 0;
			LongWait inner("mutex_lock", &g_object, nullptr, 2);
			inner.SetWaitObject(&other);
			if (Waits(e) != 1 || std::strcmp(e[0].v.kind, "mutex_lock") != 0 || e[0].v.object != &other || e[0].v.detail != 2) return false;
		}
		return Waits(e) == 1 && std::strcmp(e[0].v.kind, "cond_wait") == 0 && e[0].v.detail == 1; // (the outer one is back)
	}, &good);
	good = good && watch.empty();

	std::printf(good ? "LongWaitTests: all cases passed\n" : "LongWaitTests: FAILED\noff: %s\non: %s\nwatch: %s\n", off.c_str(), on.c_str(), watch.c_str());
	return good ? 0 : 1;
}
