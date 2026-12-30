// What a program has that was started by kyty-gpu-right, and what Kyty makes of it (src/common/gpuPriorityRight.h). For run.sh.
#include "common/gpuPriorityRight.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/auxv.h>
#include <sys/wait.h>

namespace Right = Common::GpuPriorityRight;

static std::string Mine() { // of this thread, permitted
	__user_cap_header_struct header {_LINUX_CAPABILITY_VERSION_3, 0};
	__user_cap_data_struct   data[2] {};
	syscall(SYS_capget, &header, data);
	const bool nice = data[0].permitted == 1u << CAP_SYS_NICE && data[1].permitted == 0;
	return nice ? "sys_nice" : data[0].permitted == 0 && data[1].permitted == 0 ? "none" : "more";
}
static std::string OfChild(char* self) {
	int  ends[2];
	char text[16] {};
	if (pipe(ends) != 0) return "?";
	if (fork() == 0) {
		dup2(ends[1], 1);
		execl(self, self, "mine", nullptr);
		_exit(1);
	}
	wait(nullptr);
	const auto n = read(ends[0], text, sizeof(text) - 1);
	return {text, static_cast<size_t>(n > 0 ? n : 0)};
}

int main(int argc, char** argv) {
	const std::string what = argc > 1 ? argv[1] : "";
	if (what == "mine") {
		std::printf("%s", Mine().c_str());
		return 0;
	}
	if (what == "start") {
		const char* path = std::getenv("LD_LIBRARY_PATH");
		std::printf("%s secure %lu dumpable %d %s\n", Mine().c_str(), getauxval(AT_SECURE), prctl(PR_GET_DUMPABLE), path != nullptr ? path : "-");
		return 0;
	}
	Right::Hide();
	const std::string child = OfChild(argv[0]);
	Right::Keep();
	if (what == "return") return 7;
	if (what == "exit") std::exit(8);
	std::string other, in_call, again;
	std::thread([&] { other = Mine(); }).join();
	const bool had = Right::Run([&] { in_call = Mine(); });
	const std::string after = Mine();
	if (Right::Run([&] { again = Mine(); }) || had != (in_call == "sys_nice")) again = "?";
	std::printf("others %s, children %s, in the call %s, after it %s, again %s, threads that keep it %d\n", other.c_str(), child == OfChild(argv[0]) ? child.c_str() : "?", in_call.c_str(), after.c_str(), again.c_str(), Right::ThreadsWithIt());
	return 0;
}
