#include "graphics/picture/titles/writeWatch.h"

#if defined(__linux__)
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/guestRead.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>

#include <dirent.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace Picture::Titles {

namespace {
constexpr size_t kPage = 4096, kRingBytes = 8 * kPage; // the kernel's ring of samples: one control page, then a power of two

// One thread's breakpoint.
struct Watched {
	int      fd   = -1;
	uint8_t* ring = nullptr; // null: refused
};
struct Sample { // PERF_SAMPLE_IP | TID | CALLCHAIN, in the kernel's layout
	uint64_t                  ip  = 0;
	uint32_t                  tid = 0;
	uint64_t                  callers_n = 0;
	std::array<uint64_t, 24>  callers {};
};

class Watch {
public:
	explicit Watch(uint64_t address): address_(address & ~3ull) {}
	void Threads(); // every thread that is not watched yet
	void Samples(); // what has been written since
	void End();

private:
	Watched Open(pid_t thread) const;
	void    Drain(uint8_t* ring);
	void    Say(const Sample& s);

	const uint64_t               address_;
	std::map<pid_t, Watched>     threads_;
	std::map<uint64_t, unsigned> writers_; // a place in the code -> how often it wrote
};

Watched Watch::Open(pid_t thread) const {
	perf_event_attr a {};
	a.type                     = PERF_TYPE_BREAKPOINT;
	a.size                     = sizeof(a);
	a.bp_type                  = HW_BREAKPOINT_W;
	a.bp_addr                  = address_;
	a.bp_len                   = HW_BREAKPOINT_LEN_4;
	a.sample_period            = 1;
	a.sample_type              = PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_CALLCHAIN;
	a.exclude_kernel           = 1;
	a.exclude_hv               = 1;
	a.exclude_callchain_kernel = 1;
	a.wakeup_events            = 1;
	Watched w;
	w.fd = static_cast<int>(syscall(SYS_perf_event_open, &a, thread, -1, -1, PERF_FLAG_FD_CLOEXEC));
	if (w.fd < 0) return w;
	void* ring = mmap(nullptr, kPage + kRingBytes, PROT_READ | PROT_WRITE, MAP_SHARED, w.fd, 0);
	w.ring     = ring == MAP_FAILED ? nullptr : static_cast<uint8_t*>(ring);
	return w;
}

void Watch::Threads() {
	DIR* tasks = opendir("/proc/self/task");
	if (tasks == nullptr) return;
	while (const dirent* e = readdir(tasks)) {
		const auto thread = static_cast<pid_t>(std::atoi(e->d_name));
		if (thread <= 0 || threads_.contains(thread)) continue;
		const Watched w = Open(thread);
		if (w.fd < 0 && threads_.empty()) LogJson("{\"event\":\"drs_watch_error\",\"errno\":%d}", errno); // (once: the rest fail alike)
		threads_[thread] = w;
	}
	closedir(tasks);
}

void Watch::Samples() {
	for (auto& [thread, w]: threads_) {
		if (w.ring != nullptr) Drain(w.ring);
	}
}

void Watch::Drain(uint8_t* ring) {
	auto*          control = reinterpret_cast<perf_event_mmap_page*>(ring);
	const uint8_t* data    = ring + kPage;
	const uint64_t head    = __atomic_load_n(&control->data_head, __ATOMIC_ACQUIRE);
	uint64_t       tail    = control->data_tail;
	const auto     take    = [&](uint64_t at, void* to, size_t n) { // (a record may go round the end)
		for (size_t i = 0; i < n; i++) static_cast<uint8_t*>(to)[i] = data[(tail + at + i) % kRingBytes];
	};
	while (tail < head) {
		perf_event_header h {};
		take(0, &h, sizeof(h));
		if (h.size < sizeof(h)) break;
		if (h.type == PERF_RECORD_SAMPLE && h.size >= 32) {
			Sample s;
			take(8, &s.ip, 8);
			take(20, &s.tid, 4);
			take(24, &s.callers_n, 8);
			s.callers_n = std::min<uint64_t>({s.callers_n, s.callers.size(), (h.size - 32u) / 8u});
			take(32, s.callers.data(), s.callers_n * 8);
			Say(s);
		}
		tail += h.size;
	}
	__atomic_store_n(&control->data_tail, tail, __ATOMIC_RELEASE);
}

void Watch::Say(const Sample& s) {
	const unsigned count = ++writers_[s.ip];
	if (count > 2 || writers_.size() > 24) return;
	std::string callers;
	for (uint64_t i = 0; i < s.callers_n; i++) {
		char text[24];
		std::snprintf(text, sizeof(text), "%s\"0x%llx\"", i != 0 ? "," : "", static_cast<unsigned long long>(s.callers[i]));
		callers += text;
	}
	uint32_t now[2] {};
	Gpu::Read(address_, now, sizeof(now));
	LogJson("{\"event\":\"drs_write\",\"ip\":\"0x%llx\",\"tid\":%u,\"render_now\":[%u,%u],\"count\":%u,\"chain\":[%s]}",
	        static_cast<unsigned long long>(s.ip), s.tid, now[0], now[1], count, callers.c_str());
}

void Watch::End() {
	std::string writers;
	for (const auto& [ip, count]: writers_) {
		char text[48];
		std::snprintf(text, sizeof(text), "%s\"0x%llx\":%u", writers.empty() ? "" : ",", static_cast<unsigned long long>(ip), count);
		writers += text;
	}
	LogJson("{\"event\":\"drs_watch_done\",\"threads\":%zu,\"writers\":{%s}}", threads_.size(), writers.c_str());
	for (const auto& [thread, w]: threads_) {
		if (w.ring != nullptr) munmap(w.ring, kPage + kRingBytes);
		if (w.fd >= 0) close(w.fd);
	}
}
} // namespace

void WatchWrites(uint64_t address) {
	Watch watch(address);
	for (int tenth = 0; tenth < 900; tenth++) {
		watch.Threads();
		watch.Samples();
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	watch.End();
}

} // namespace Picture::Titles
#endif
