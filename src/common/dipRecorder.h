#ifndef COMMON_DIPRECORDER_H_
#define COMMON_DIPRECORDER_H_

// KYTY_DIP_RECORDER=1 (off by default, read once): what every part of Kyty did around a frame dip.
//
// Events (lock waits, guest waits, reads, command scans, submissions, ...) go into a ring in memory all the time; nothing
// is written while the frames are on time. A frame over 45 ms, or a second whose average is over 35.5 ms, writes the
// seconds around it to a file: from 4 s before the trigger to 2 s after it. A dip that goes on gives further files that
// carry on where the last one ended. tools/dip-recorder/dipreport.py reads them.
//   KYTY_DIP_RECORDER_DIR=<dir>    where (default ${XDG_DATA_HOME:-~/.local/share}/KytyPS5-Native/dips)
//   KYTY_DIP_RECORDER_FRAME_MS, KYTY_DIP_RECORDER_AVG_MS   the two triggers (45, 35.5; for a title at 30 fps)
//   KYTY_DIP_RECORDER_MAX=<n>      files a run may write (150, a few MB each)
// A sampler thread ("kyty-diprec") adds the GPU clock, memory counters and each thread's run and queue time.
// Header only and without other Kyty parts, so that every program that compiles a hooked file still links.

#include <atomic>
#include <cstdint>
#include <cstdlib>

#if defined(__linux__)
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Common::DipRecorder {

// What `a`, `b` and `c` hold per kind. Names: a pointer to a string literal, written out with the file.
enum class Kind : uint16_t {
	Flip = 1,     // a frame: dur = since the last one
	GemWait,      // waited for the backing lock: a = who (name), b = who held it before (name)
	GemHold,      // held it: a = who (name)
	Block,        // a 16 MiB block made resident: a = index, b = ns creating the buffer, c = ns on the mover
	GuestWait,    // a guest wait: a = kind (name), b = object, c = last signaler (tid << 32 | us before the wait's end, 0: none)
	Piece,        // a file piece: a = bytes, b = us in the queue, c = ns of CPU time (dur - c: drive or run queue)
	Submission,   // an APR (a = 0) or AMM (a = 1) submission from submit to done: b = commands, c = priority
	ReadWait,     // WaitCommandBuffer: a = id
	Scan,         // a command buffer walked: a = dwords, b = 1 compute, c = ns of CPU time
	Rewind,       // the worker stopped at a REWIND the title had not set valid
	FlipAhead,    // the host's flip passes queued ahead
	Cs,           // DRM_IOCTL_AMDGPU_CS: a = tries
	Flush,        // live TLB flush
	Winmap,       // window map ioctl: a = ops
	Sound,        // one reverb job
	Pad,          // a pad call: a = name
	Thread,       // sampler: tid's last period: dur = ran (us), a = waited for a CPU (us), b = CPU it is on, c = switches
	System,       // sampler: a = GPU MHz, b = MemFree MiB, c = MemAvailable MiB
	Counter,      // sampler: a = name, b = growth in the last period
	GpuBusy,      // the graphics ring worked: dur
	ListWait,     // a mapping call, with the backing lock, waited for a submission's ioctl to close a buffer: a = who (name)
};

// Counters the hot paths add to; the sampler records what they grew by.
struct Counters {
	std::atomic<uint64_t> winmap_ops {0}, winmap_ns {0}, piece_bytes {0}, reader_wakes {0}, reader_empty {0}, cs_calls {0},
	    gem_locks {0};
};
inline Counters g_counters;

#if defined(__linux__)

struct Record {
	std::atomic<uint64_t> end_ns {0}; // CLOCK_MONOTONIC; 0 while written
	uint32_t              dur_us = 0;
	uint32_t              tid    = 0;
	uint64_t              kind   = 0;
	uint64_t              a = 0, b = 0, c = 0;
};
static_assert(sizeof(Record) == 48);

inline bool On() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_DIP_RECORDER");
		return v != nullptr && v[0] == '1';
	}();
	return on;
}
inline uint64_t Now() {
	struct timespec t {};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}
inline uint64_t CpuNow() {
	struct timespec t {};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}
inline uint32_t Tid() {
	thread_local const auto tid = static_cast<uint32_t>(::syscall(SYS_gettid));
	return tid;
}

class Recorder {
public:
	static constexpr uint64_t kRecords = 1u << 19u; // 24 MB; ~15 s at 35 000 a second
	static constexpr uint64_t kPeriod  = 50000000;  // the sampler's, ns

	static Recorder& Instance() {
		static auto* r = new Recorder; // never destroyed: threads record until the process ends
		return *r;
	}
	void Add(Kind kind, uint64_t end, uint64_t dur_ns, uint64_t a, uint64_t b, uint64_t c, uint32_t tid) {
		Record& r = m_ring[m_at.fetch_add(1, std::memory_order_relaxed) % kRecords];
		r.end_ns.store(0, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		r.dur_us = static_cast<uint32_t>(std::min<uint64_t>(dur_ns / 1000, UINT32_MAX));
		r.tid    = tid;
		r.kind   = static_cast<uint64_t>(kind);
		r.a      = a;
		r.b      = b;
		r.c      = c;
		r.end_ns.store(end, std::memory_order_release);
	}
	// Every flip, from one thread at a time or several: the triggers.
	void Flip() {
		const uint64_t now  = Now();
		const uint64_t last = m_last_flip.exchange(now, std::memory_order_acq_rel);
		if (last == 0 || now <= last) {
			return;
		}
		const uint64_t dur = now - last;
		Add(Kind::Flip, now, dur, 0, 0, 0, Tid());
		if (dur > 1000000000ull) { // loading, or a pause: not a dip, and the average starts again
			m_avg_us.store(0, std::memory_order_relaxed);
			return;
		}
		// Average over about a second: each frame weighs its share of it.
		const double us  = static_cast<double>(dur) / 1e3;
		double       avg = m_avg_us.load(std::memory_order_relaxed);
		avg              = avg == 0.0 ? us : avg + (us - avg) * std::min(1.0, us / 1e6);
		m_avg_us.store(avg, std::memory_order_relaxed);
		if (us > m_frame_us || avg > m_average_us) {
			uint64_t none = 0;
			m_trigger.compare_exchange_strong(none, now, std::memory_order_acq_rel);
		}
	}
	// Who signaled an object last (a hash of its address; a collision names a wrong thread, which the time mostly shows).
	void Signal(const void* object) {
		m_signals[Hash(object)].store((static_cast<uint64_t>(Tid()) << 32u) | ((Now() / 1000) & 0xffffffffu), std::memory_order_relaxed);
	}
	// tid << 32 | us between the signal and `end`, when it came within the wait of `dur`; else 0.
	uint64_t Signaler(const void* object, uint64_t end, uint64_t dur) const {
		const uint64_t s   = m_signals[Hash(object)].load(std::memory_order_relaxed);
		const uint32_t ago = static_cast<uint32_t>(end / 1000) - static_cast<uint32_t>(s);
		return s != 0 && object != nullptr && ago <= dur / 1000 + 1 ? (s & 0xffffffff00000000ull) | ago : 0;
	}

private:
	struct TaskFile {
		int      fd = -1;
		uint64_t ran = 0, waited = 0, switches = 0;
		bool     seen = false;
	};

	static size_t Hash(const void* p) { return (reinterpret_cast<uintptr_t>(p) * 0x9e3779b97f4a7c15ull) >> 52u; }
	static double EnvMs(const char* name, double fallback) {
		const char*  v = std::getenv(name);
		const double d = v != nullptr ? std::atof(v) : 0.0;
		return (d > 0.0 ? d : fallback) * 1e3;
	}

	Recorder(): m_ring(new Record[kRecords]) {
		m_frame_us   = EnvMs("KYTY_DIP_RECORDER_FRAME_MS", 45.0);
		m_average_us = EnvMs("KYTY_DIP_RECORDER_AVG_MS", 35.5);
		if (const char* v = std::getenv("KYTY_DIP_RECORDER_MAX"); v != nullptr && std::atoi(v) > 0) {
			m_max_files = std::atoi(v);
		}
		if (const char* v = std::getenv("KYTY_DIP_RECORDER_DIR"); v != nullptr && v[0] != '\0') {
			m_dir = v;
		} else {
			const char* data = std::getenv("XDG_DATA_HOME");
			const char* home = std::getenv("HOME");
			m_dir = (data != nullptr && data[0] != '\0' ? std::string(data) : std::string(home != nullptr ? home : "/tmp") + "/.local/share") +
			        "/KytyPS5-Native";
			::mkdir(m_dir.c_str(), 0755);
			m_dir += "/dips";
		}
		::mkdir(m_dir.c_str(), 0755);
		std::fprintf(stderr, "[dip-recorder] on: frames over %.1f ms or a second over %.1f ms on average go to %s\n", m_frame_us / 1e3,
		             m_average_us / 1e3, m_dir.c_str());
		std::thread([this] { Sample(); }).detach();
	}

public: // (the GPU's clock, for others that log it beside a time)
	static bool ReadFile(int fd, char* text, size_t size) {
		const ssize_t n = fd >= 0 ? ::pread(fd, text, size - 1, 0) : -1;
		text[n > 0 ? n : 0] = 0;
		return n > 0;
	}
	static uint64_t Field(const char* text, const char* name) {
		const char* p = std::strstr(text, name);
		return p != nullptr ? std::strtoull(p + std::strlen(name), nullptr, 10) : 0;
	}
	static int OpenGpuClock() {
		int fd = -1;
		if (DIR* dir = ::opendir("/sys/class/hwmon"); dir != nullptr) {
			while (const auto* e = ::readdir(dir)) {
				const std::string base = std::string("/sys/class/hwmon/") + e->d_name;
				char              name[32];
				const int         n = ::open((base + "/name").c_str(), O_RDONLY | O_CLOEXEC);
				if (ReadFile(n, name, sizeof(name)) && std::strncmp(name, "amdgpu", 6) == 0) {
					fd = ::open((base + "/freq1_input").c_str(), O_RDONLY | O_CLOEXEC);
				}
				if (n >= 0) {
					::close(n);
				}
				if (fd >= 0) {
					break;
				}
			}
			::closedir(dir);
		}
		return fd;
	}

private:
	void ListTasks() {
		for (auto& [tid, t]: m_tasks) {
			t.seen = false;
		}
		if (DIR* dir = ::opendir("/proc/self/task"); dir != nullptr) {
			while (const auto* e = ::readdir(dir)) {
				const auto tid = static_cast<uint32_t>(std::strtoul(e->d_name, nullptr, 10));
				if (tid == 0) {
					continue;
				}
				auto [it, fresh] = m_tasks.try_emplace(tid);
				it->second.seen  = true;
				if (fresh) {
					it->second.fd = ::open((std::string("/proc/self/task/") + e->d_name + "/schedstat").c_str(), O_RDONLY | O_CLOEXEC);
					char text[96];
					if (ReadFile(it->second.fd, text, sizeof(text))) {
						(void)Parse(text, &it->second);
					}
				}
			}
			::closedir(dir);
		}
		for (auto it = m_tasks.begin(); it != m_tasks.end();) {
			if (!it->second.seen) {
				if (it->second.fd >= 0) {
					::close(it->second.fd);
				}
				it = m_tasks.erase(it);
			} else {
				++it;
			}
		}
	}
	// "ran waited switches" (ns, ns, count): the growth since the last call, kept in *t.
	static std::array<uint64_t, 3> Parse(const char* text, TaskFile* t) {
		char*          end      = nullptr;
		const uint64_t ran      = std::strtoull(text, &end, 10);
		const uint64_t waited   = std::strtoull(end, &end, 10);
		const uint64_t switches = std::strtoull(end, &end, 10);
		const std::array<uint64_t, 3> d {ran - t->ran, waited - t->waited, switches - t->switches};
		t->ran      = ran;
		t->waited   = waited;
		t->switches = switches;
		return d;
	}

	void Sample() {
		pthread_setname_np(pthread_self(), "kyty-diprec");
		const int clock_fd  = OpenGpuClock();
		const int vmstat_fd = ::open("/proc/vmstat", O_RDONLY | O_CLOEXEC);
		const int mem_fd    = ::open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
		static constexpr std::array<const char*, 9> kVm {"\nallocstall_normal ", "\nallocstall_movable ", "\npgscan_direct ",
		                                                 "\npgsteal_kswapd ",    "\npgsteal_direct ",     "\ncompact_stall ",
		                                                 "\npgmajfault ",        "\npgfault ",            "\npswpin "};
		static constexpr std::array<const char*, 7> kOwn {"winmap_ops",   "winmap_us", "piece_KiB", "reader_wakes",
		                                                  "reader_empty", "cs_calls",  "gem_locks"};
		std::array<uint64_t, kVm.size()>  vm {};
		std::array<uint64_t, kOwn.size()> own {};
		std::vector<char>                 text(65536);
		bool                              first = true;
		uint64_t                          next  = Now();
		for (uint64_t tick = 0;; tick++) {
			next += kPeriod;
			if (const uint64_t now = Now(); next < now) {
				next = now; // late: no burst of samples to catch up
			}
			struct timespec at {static_cast<time_t>(next / 1000000000ull), static_cast<long>(next % 1000000000ull)};
			while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, nullptr) == EINTR) {
			}
			const uint64_t now = Now();
			// The clock and free memory.
			uint64_t mhz = 0;
			if (ReadFile(clock_fd, text.data(), text.size())) {
				mhz = std::strtoull(text.data(), nullptr, 10) / 1000000;
			}
			(void)ReadFile(mem_fd, text.data(), text.size());
			Add(Kind::System, now, now - next, mhz, Field(text.data(), "MemFree:") >> 10u, Field(text.data(), "MemAvailable:") >> 10u, 0);
			// What the counters grew by.
			if (ReadFile(vmstat_fd, text.data(), text.size())) {
				for (size_t i = 0; i < kVm.size(); i++) {
					const uint64_t v = Field(text.data(), kVm[i]);
					if (!first && v != vm[i]) {
						Add(Kind::Counter, now, 0, reinterpret_cast<uintptr_t>(kVm[i] + 1), v - vm[i], 0, 0);
					}
					vm[i] = v;
				}
			}
			const auto&                             g = g_counters;
			const std::array<uint64_t, kOwn.size()> o {g.winmap_ops,           g.winmap_ns / 1000, g.piece_bytes >> 10u, g.reader_wakes,
			                                           g.reader_empty, g.cs_calls,         g.gem_locks};
			for (size_t i = 0; i < kOwn.size(); i++) {
				if (!first && o[i] != own[i]) {
					Add(Kind::Counter, now, 0, reinterpret_cast<uintptr_t>(kOwn[i]), o[i] - own[i], 0, 0);
				}
				own[i] = o[i];
			}
			first = false;
			// Each thread's run and queue time, every other tick; the list of threads every 2 s.
			if (tick % 40 == 0) {
				ListTasks();
			}
			if (tick % 2 == 0) {
				for (auto& [tid, t]: m_tasks) {
					char line[96];
					if (!ReadFile(t.fd, line, sizeof(line))) {
						continue;
					}
					const auto d = Parse(line, &t);
					if (d[0] >= 200000 || d[1] >= 200000) { // under 0.2 ms of either: idle
						Add(Kind::Thread, now, d[0], d[1] / 1000, 0, d[2], tid);
					}
				}
			}
			// 2 s after a trigger: the seconds around it, on a thread of its own at idle priority.
			if (const uint64_t trigger = m_trigger.load(std::memory_order_acquire); trigger != 0 && now >= trigger + 2000000000ull &&
			                                                                        !m_writing.load(std::memory_order_acquire)) {
				if (m_files < m_max_files) {
					m_files++;
					m_writing.store(true, std::memory_order_release);
					const uint64_t from = std::max(m_written_to, trigger - std::min<uint64_t>(trigger, 4000000000ull));
					m_written_to        = now;
					std::thread([this, from, now, trigger, file = m_files] { Write(from, now, trigger, file); }).detach();
				}
				m_trigger.store(0, std::memory_order_release);
			}
		}
	}

	static bool HasName(Kind k, int field) {
		switch (k) {
			case Kind::GemWait: return field <= 1;
			case Kind::GemHold:
			case Kind::ListWait:
			case Kind::GuestWait:
			case Kind::Pad:
			case Kind::Counter: return field == 0;
			default: return false;
		}
	}
	// "KYTYDIP1", then text up to a line "RECORDS <n>": the trigger, the names and the threads; then n records.
	void Write(uint64_t from, uint64_t to, uint64_t trigger, int number) {
		pthread_setname_np(pthread_self(), "kyty-dipwrite");
		::setpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)), 19);
		struct Out {
			uint64_t end_ns;
			uint32_t dur_us, tid;
			uint64_t kind, a, b, c;
		};
		static_assert(sizeof(Out) == sizeof(Record));
		std::vector<Out>                   out;
		std::map<uint64_t, std::string>    names;
		const uint64_t                     at = m_at.load(std::memory_order_acquire);
		for (uint64_t i = at > kRecords ? at - kRecords : 0; i < at; i++) {
			const Record&  r   = m_ring[i % kRecords];
			const uint64_t end = r.end_ns.load(std::memory_order_acquire);
			if (end == 0 || end < from || end > to) {
				continue;
			}
			const Out o {end, r.dur_us, r.tid, r.kind, r.a, r.b, r.c};
			std::atomic_thread_fence(std::memory_order_acquire);
			if (r.end_ns.load(std::memory_order_relaxed) != end) {
				continue; // written again meanwhile
			}
			const auto kind = static_cast<Kind>(o.kind);
			if (HasName(kind, 0) && o.a != 0) {
				names.try_emplace(o.a, reinterpret_cast<const char*>(o.a));
			}
			if (HasName(kind, 1) && o.b != 0) {
				names.try_emplace(o.b, reinterpret_cast<const char*>(o.b));
			}
			out.push_back(o);
		}
		char       stamp[32];
		const auto wall = std::time(nullptr);
		struct tm  local {};
		localtime_r(&wall, &local);
		std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
		const std::string path = m_dir + "/dip-" + stamp + "-" + std::to_string(::getpid()) + "-" + std::to_string(number) + ".bin";
		if (std::FILE* f = std::fopen(path.c_str(), "wbe"); f != nullptr) {
			std::fprintf(f, "KYTYDIP1\nTRIGGER %llu\nFROM %llu\nTO %llu\n", static_cast<unsigned long long>(trigger),
			             static_cast<unsigned long long>(from), static_cast<unsigned long long>(to));
			for (const auto& [p, name]: names) {
				std::fprintf(f, "NAME %llu %s\n", static_cast<unsigned long long>(p), name.c_str());
			}
			// Every thread now: name, scheduling class and priority, nice value, CPUs. Many guest threads share a name.
			if (DIR* dir = ::opendir("/proc/self/task"); dir != nullptr) {
				while (const auto* e = ::readdir(dir)) {
					const auto tid = static_cast<pid_t>(std::strtol(e->d_name, nullptr, 10));
					if (tid == 0) {
						continue;
					}
					char      name[32] = "?";
					const int fd       = ::open((std::string("/proc/self/task/") + e->d_name + "/comm").c_str(), O_RDONLY | O_CLOEXEC);
					(void)ReadFile(fd, name, sizeof(name));
					if (fd >= 0) {
						::close(fd);
					}
					name[std::strcspn(name, "\n")] = 0;
					cpu_set_t set;
					CPU_ZERO(&set);
					uint64_t mask = 0;
					if (sched_getaffinity(tid, sizeof(set), &set) == 0) {
						for (int cpu = 0; cpu < 64; cpu++) {
							mask |= CPU_ISSET(cpu, &set) ? 1ull << cpu : 0ull;
						}
					}
					struct sched_param param {};
					(void)sched_getparam(tid, &param);
					std::fprintf(f, "THREAD %d %d %d %d %llx %s\n", tid, sched_getscheduler(tid), param.sched_priority,
					             ::getpriority(PRIO_PROCESS, static_cast<id_t>(tid)), static_cast<unsigned long long>(mask), name);
				}
				::closedir(dir);
			}
			std::fprintf(f, "RECORDS %zu\n", out.size());
			const bool ok = std::fwrite(out.data(), sizeof(Out), out.size(), f) == out.size();
			if (std::fclose(f) != 0 || !ok) {
				std::fprintf(stderr, "[dip-recorder] could not write %s\n", path.c_str());
			}
		}
		m_writing.store(false, std::memory_order_release);
	}

	std::unique_ptr<Record[]>               m_ring;
	std::atomic<uint64_t>                   m_at {0};
	std::atomic<uint64_t>                   m_last_flip {0}, m_trigger {0};
	std::atomic<double>                     m_avg_us {0.0};
	std::array<std::atomic<uint64_t>, 4096> m_signals {};
	double                                  m_frame_us = 0, m_average_us = 0;
	std::string                             m_dir;
	std::atomic<bool>                       m_writing {false};
	int                                     m_max_files = 150, m_files = 0; // the sampler's
	uint64_t                                m_written_to = 0;
	std::map<uint32_t, TaskFile>            m_tasks;
};

// An event that ended now (or at `end`) and began at `t0`, both of Now().
inline void AddEnd(Kind kind, uint64_t t0, uint64_t end, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) {
	Recorder::Instance().Add(kind, end, end > t0 ? end - t0 : 0, a, b, c, Tid());
}
inline void Add(Kind kind, uint64_t t0, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) { AddEnd(kind, t0, Now(), a, b, c); }
inline void Flip() {
	if (On()) {
		Recorder::Instance().Flip();
	}
}
inline void Signal(const void* object) {
	if (On()) {
		Recorder::Instance().Signal(object);
	}
}

#else // the recorder is for Linux

inline constexpr bool On() { return false; }
inline uint64_t       Now() { return 0; }
inline uint64_t       CpuNow() { return 0; }
inline void           AddEnd(Kind, uint64_t, uint64_t, uint64_t = 0, uint64_t = 0, uint64_t = 0) {}
inline void           Add(Kind, uint64_t, uint64_t = 0, uint64_t = 0, uint64_t = 0) {}
inline void           Flip() {}
inline void           Signal(const void*) {}

#endif

inline uint64_t Name(const char* literal) { return reinterpret_cast<uintptr_t>(literal); }
inline void     Count(std::atomic<uint64_t>& counter, uint64_t n = 1) {
	if (On()) {
		counter.fetch_add(n, std::memory_order_relaxed);
	}
}

// The time from here to the end of the scope, recorded when it is at least `min_us`.
class Scope {
public:
	explicit Scope(Kind kind, uint64_t min_us = 0, uint64_t a = 0, uint64_t b = 0)
	    : m_t0(On() ? Now() : 0), m_min(min_us * 1000), m_kind(kind), m_a(a), m_b(b) {}
	~Scope() {
		if (m_t0 != 0) {
			if (const uint64_t end = Now(); end - m_t0 >= m_min) {
				AddEnd(m_kind, m_t0, end, m_a, m_b);
			}
		}
	}
	Scope(const Scope&)            = delete;
	Scope& operator=(const Scope&) = delete;

private:
	uint64_t m_t0, m_min;
	Kind     m_kind;
	uint64_t m_a, m_b;
};

} // namespace Common::DipRecorder

#endif // COMMON_DIPRECORDER_H_
