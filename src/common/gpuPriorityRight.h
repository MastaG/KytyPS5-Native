// The right to a GPU queue of high priority: amdgpu gives one only to a process with CAP_SYS_NICE. Kyty may be started with it (as an ambient capability, by a small
// starter, tools/bc250-gpu-right); without it everything here does nothing. The right is used for one call, the making of the Vulkan device, before the title's code runs: one
// thread keeps it until then. The emulator's other threads and its child processes do not have it. A thread that the driver begins inside that call does, and keeps it.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Common::GpuPriorityRight {

#if defined(__linux__)
namespace Detail {
inline constexpr uint32_t kBit = 1u << CAP_SYS_NICE; // (below 32: the first word)

inline bool Has() { // this thread may raise it
	__user_cap_header_struct header {_LINUX_CAPABILITY_VERSION_3, 0};
	__user_cap_data_struct   data[2] {};
	return ::syscall(SYS_capget, &header, data) == 0 && (data[0].permitted & kBit) != 0;
}
// This thread's capabilities from here on: this one alone, in use or kept, or none.
inline void Set(bool kept, bool in_use) {
	__user_cap_header_struct header {_LINUX_CAPABILITY_VERSION_3, 0};
	__user_cap_data_struct   data[2] {};
	data[0].permitted = kept ? kBit : 0;
	data[0].effective = in_use ? kBit : 0;
	::syscall(SYS_capset, &header, data);
}
struct Keeper {
	std::promise<std::function<void()>> work;
	std::thread                         thread;
};
inline Keeper* g_keeper = nullptr; // (never deleted: Kyty may end before a device is made, and a thread that waits must not be destroyed)
} // namespace Detail

// First thing in main: what is started from here on does not get it.
inline void Hide() {
	if (::getuid() == 0 || !Detail::Has()) return;
	::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
	Detail::Set(true, false);
}
// In a child that was forked and runs on.
inline void Drop() {
	if (::getuid() != 0 && Detail::Has()) Detail::Set(false, false);
}
// Before any other thread, after the last fork: from here on one thread alone has it.
inline void Keep() {
	if (::getuid() == 0 || !Detail::Has()) return;
	auto* const keeper = Detail::g_keeper = new Detail::Keeper;
	keeper->thread                        = std::thread([keeper] {
		const auto work = keeper->work.get_future().get();
		Detail::Set(true, true);
		work();
		Detail::Set(false, false);
	});
	Detail::Set(false, false);
}
// Runs `work` with the right, if there is one, and gives it up for good. True: there was one.
inline bool Run(std::function<void()> work) {
	auto* const keeper = std::exchange(Detail::g_keeper, nullptr);
	if (keeper == nullptr) {
		work();
		return false;
	}
	keeper->work.set_value(std::move(work));
	keeper->thread.join();
	return true;
}
// How many threads of this process have it now; -1: not known.
inline int ThreadsWithIt() {
	std::error_code error;
	int             count = 0;
	for (std::filesystem::directory_iterator task("/proc/self/task", error), end; !error && task != end; task.increment(error)) {
		std::ifstream status(task->path() / "status");
		for (std::string line; std::getline(status, line);) {
			if (line.rfind("CapPrm:", 0) == 0) count += (std::strtoull(line.c_str() + 7, nullptr, 16) & Detail::kBit) != 0 ? 1 : 0;
		}
	}
	return error ? -1 : count;
}
#else
inline void Hide() {}
inline void Drop() {}
inline void Keep() {}
inline bool Run(const std::function<void()>& work) { return work(), false; }
inline int  ThreadsWithIt() { return -1; }
#endif

} // namespace Common::GpuPriorityRight
