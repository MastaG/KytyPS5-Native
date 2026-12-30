#include "common/hostStats.h"

#include "common/config.h"
#include "common/timer.h"

#include <algorithm>
#include <array>
#include <thread>
#include <unordered_map>

#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace Common {

namespace {

// Cumulative counters; rates come from the difference between two samples.
struct Counters {
	struct Thread {
		uint64_t    cpu_ns;
		std::string name;
	};
	std::optional<uint64_t>              process_cpu_ns;
	std::optional<uint64_t>              system_busy;
	std::optional<uint64_t>              system_total;
	std::optional<uint64_t>              context_switches;
	std::optional<uint64_t>              page_faults;
	std::optional<uint64_t>              page_ins;
	std::optional<uint64_t>              disk_read;
	std::optional<uint64_t>              disk_write;
	std::unordered_map<uint64_t, Thread> threads;
	uint64_t                             wall_ns = 0;
};

void SampleRusage(Counters& now) {
	rusage usage {};
	if (getrusage(RUSAGE_SELF, &usage) != 0) {
		return;
	}
	const auto to_ns = [](const timeval& time) {
		return static_cast<uint64_t>(time.tv_sec) * 1000000000u +
		       static_cast<uint64_t>(time.tv_usec) * 1000u;
	};
	now.process_cpu_ns   = to_ns(usage.ru_utime) + to_ns(usage.ru_stime);
	now.context_switches = static_cast<uint64_t>(usage.ru_nvcsw + usage.ru_nivcsw);
	now.page_faults      = static_cast<uint64_t>(usage.ru_minflt + usage.ru_majflt);
	now.page_ins         = static_cast<uint64_t>(usage.ru_majflt);
}

using ProcValues = std::unordered_map<std::string, uint64_t>;

// Reads "<key>: <number> [kB]" lines; kB values are returned in bytes.
ProcValues ReadProcValues(const char* path) {
	ProcValues    values;
	std::ifstream file(path);
	std::string   line;
	while (std::getline(file, line)) {
		const auto colon = line.find(':');
		if (colon == std::string::npos) {
			continue;
		}
		std::istringstream stream(line.substr(colon + 1));
		uint64_t           number = 0;
		std::string        unit;
		if (stream >> number) {
			stream >> unit;
			values[line.substr(0, colon)] = unit == "kB" ? number * 1024u : number;
		}
	}
	return values;
}

std::optional<uint64_t> Find(const ProcValues& values, const char* key) {
	const auto it = values.find(key);
	return it != values.end() ? std::optional(it->second) : std::nullopt;
}

// The GPU's busy share from GRBM_STATUS (GUI_ACTIVE), as radeontop reads it: the kernel reports no load on every
// GPU (the BC-250's does not). A thread of its own samples it, and only while it is wanted.
struct GpuBusy {
	struct Query { // drm_amdgpu_info with its read_mmr_reg member
		uint64_t return_pointer;
		uint32_t return_size;
		uint32_t query;
		uint32_t dword_offset;
		uint32_t count;
		uint32_t instance;
		uint32_t flags;
	};

	std::atomic<uint64_t> busy {0};
	std::atomic<uint64_t> total {0};
	std::atomic<bool>     wanted {false};
	std::jthread          thread;
	bool                  tried = false;

	static bool ReadStatus(int fd, uint32_t* value) {
		Query query {reinterpret_cast<uintptr_t>(value), 4, 0x15 /* AMDGPU_INFO_READ_MMR_REG */, 0x2004 /* GRBM_STATUS */, 1,
		             0xffffffffu, 0};
		return ioctl(fd, _IOW('d', 0x45, Query), &query) == 0;
	}

	static int Open() {
		for (int i = 128; i < 192; i++) {
			std::string   vendor;
			std::ifstream vendor_file("/sys/class/drm/renderD" + std::to_string(i) + "/device/vendor");
			vendor_file >> vendor;
			if (vendor != "0x1002") {
				continue;
			}
			const int fd = ::open(("/dev/dri/renderD" + std::to_string(i)).c_str(), O_RDWR | O_CLOEXEC);
			if (fd < 0) {
				continue;
			}
			uint32_t value = 0;
			if (ReadStatus(fd, &value)) {
				return fd;
			}
			::close(fd);
		}
		return -1;
	}

	void Want(bool on) {
		wanted.store(on, std::memory_order_relaxed);
		if (!on || tried) {
			return;
		}
		tried        = true;
		const int fd = Open();
		if (fd < 0) {
			return;
		}
		thread = std::jthread([this, fd](const std::stop_token& stop) {
			while (!stop.stop_requested()) {
				if (wanted.load(std::memory_order_relaxed)) {
					uint32_t value = 0;
					if (ReadStatus(fd, &value)) {
						total.fetch_add(1, std::memory_order_relaxed);
						if (((value >> 31u) & 1u) != 0) {
							busy.fetch_add(1, std::memory_order_relaxed);
						}
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				} else {
					std::this_thread::sleep_for(std::chrono::milliseconds(200));
				}
			}
			::close(fd);
		});
	}

	// The share since the last call, 200 samples a second; nothing until there are enough.
	std::optional<double> Take() {
		const uint64_t samples = total.exchange(0, std::memory_order_relaxed);
		const uint64_t active  = busy.exchange(0, std::memory_order_relaxed);
		return samples >= 20 ? std::optional(100.0 * static_cast<double>(active) / static_cast<double>(samples)) : std::nullopt;
	}
};

struct PlatformState {
	std::vector<std::array<uint64_t, 2>> cores; // Each core's total and busy ticks at the last sample.
	GpuBusy                              gpu;
};

void WantGpuLoad(PlatformState& state, bool wanted) {
	state.gpu.Want(wanted);
}

void SampleThreads(HostStats& stats, Counters& now) {
	static const double ns_per_tick = 1e9 / static_cast<double>(std::max(sysconf(_SC_CLK_TCK), 1L));
	std::error_code     error;
	uint32_t            count = 0;
	for (std::filesystem::directory_iterator it("/proc/self/task", error), end; !error && it != end;
	     it.increment(error)) {
		count++;
		std::ifstream stat_file(it->path() / "stat");
		std::string   stat;
		uint64_t      id = 0;
		if (!(stat_file >> id)) {
			continue; // The thread may have exited during enumeration.
		}
		std::getline(stat_file, stat);
		const auto close = stat.rfind(')');
		if (close == std::string::npos) {
			continue;
		}
		// Fields after the command name start at field 3 (state); utime and stime are 14 and 15.
		std::istringstream fields(stat.substr(close + 2));
		std::string        field;
		for (int index = 3; index < 14 && fields >> field; index++) {
		}
		uint64_t user   = 0;
		uint64_t system = 0;
		if (!(fields >> user >> system)) {
			continue;
		}
		auto& thread  = now.threads[id];
		thread.cpu_ns = static_cast<uint64_t>(static_cast<double>(user + system) * ns_per_tick);
		std::ifstream name_file(it->path() / "comm");
		std::getline(name_file, thread.name);
	}
	if (!error) {
		stats.thread_count = count;
	}
}

void SamplePlatform(PlatformState& state, HostStats& stats, Counters& now) {
	SampleRusage(now);

	std::ifstream cpu_file("/proc/stat");
	std::string   label;
	if (cpu_file >> label && label == "cpu") {
		uint64_t total = 0;
		uint64_t idle  = 0;
		uint64_t value = 0;
		for (int index = 0; index < 8 && cpu_file >> value; index++) {
			total += value;
			if (index == 3 || index == 4) { // idle, iowait
				idle += value;
			}
		}
		now.system_total = total;
		now.system_busy  = total - idle;
	}

	// Each logical core's share since the previous sample, from the "cpuN" lines.
	{
		std::ifstream cores("/proc/stat");
		std::string   core_line;
		size_t        index = 0;
		while (std::getline(cores, core_line)) {
			if (core_line.size() < 4 || core_line.rfind("cpu", 0) != 0 || core_line[3] < '0' || core_line[3] > '9') {
				continue;
			}
			std::istringstream fields(core_line);
			std::string        name;
			fields >> name;
			uint64_t total = 0;
			uint64_t idle  = 0;
			uint64_t value = 0;
			for (int i = 0; i < 8 && fields >> value; i++) {
				total += value;
				if (i == 3 || i == 4) {
					idle += value;
				}
			}
			const uint64_t busy = total - idle;
			if (index < state.cores.size() && total > state.cores[index][0] && busy >= state.cores[index][1]) {
				stats.core_percent.push_back(std::clamp(static_cast<double>(busy - state.cores[index][1]) /
				                                            static_cast<double>(total - state.cores[index][0]) * 100.0,
				                                        0.0, 100.0));
			}
			if (index >= state.cores.size()) {
				state.cores.resize(index + 1);
			}
			state.cores[index] = {total, busy};
			index++;
		}
	}

	// Temperatures, clock and power from the hwmon nodes of the CPU (k10temp) and the GPU (amdgpu).
	{
		std::error_code error;
		for (std::filesystem::directory_iterator it("/sys/class/hwmon", error), end; !error && it != end;
		     it.increment(error)) {
			std::string   name;
			std::ifstream name_file(it->path() / "name");
			name_file >> name;
			const auto number = [&](const char* file, double divisor) -> std::optional<double> {
				std::ifstream node(it->path() / file);
				double        value = 0.0;
				if (node >> value) {
					return value / divisor;
				}
				return std::nullopt;
			};
			if (name == "k10temp") {
				stats.cpu_temp_c = number("temp1_input", 1000.0);
			} else if (name == "amdgpu") {
				stats.gpu_temp_c   = number("temp1_input", 1000.0);
				stats.gpu_power_w  = number("power1_average", 1e6);
				stats.gpu_clock_mhz = number("freq1_input", 1e6);
			}
		}
		stats.gpu_percent = state.gpu.Take();
	}

	const auto status         = ReadProcValues("/proc/self/status");
	stats.process_memory      = Find(status, "VmRSS");
	stats.process_resident    = Find(status, "VmRSS");
	stats.process_file_backed = Find(status, "RssFile");
	stats.process_compressed  = Find(status, "VmSwap");
	stats.process_virtual     = Find(status, "VmSize");

	const auto io  = ReadProcValues("/proc/self/io");
	now.disk_read  = Find(io, "read_bytes");
	now.disk_write = Find(io, "write_bytes");

	const auto memory    = ReadProcValues("/proc/meminfo");
	const auto total     = Find(memory, "MemTotal");
	const auto available = Find(memory, "MemAvailable");
	if (total && available && *available <= *total) {
		stats.system_memory_total = total;
		stats.system_memory_used  = *total - *available;
	}
	stats.system_free = Find(memory, "MemFree");
	if (const auto cached = Find(memory, "Cached")) {
		stats.system_cached = *cached + Find(memory, "Buffers").value_or(0);
	}
	const auto swap_total = Find(memory, "SwapTotal");
	const auto swap_free  = Find(memory, "SwapFree");
	if (swap_total && swap_free && *swap_free <= *swap_total) {
		stats.swap_total = swap_total;
		stats.swap_used  = *swap_total - *swap_free;
	}

	// Pressure stall information: share of the last 10 s some task waited on memory.
	std::ifstream pressure("/proc/pressure/memory");
	std::string   kind;
	std::string   average;
	double        stalled = 0.0;
	if (pressure >> kind >> average && kind == "some" && average.rfind("avg10=", 0) == 0 &&
	    std::istringstream(average.substr(6)) >> stalled) {
		stats.memory_stall_percent = stalled;
		std::string rest;
		double      full = 0.0;
		if (std::getline(pressure, rest) && pressure >> kind >> average && kind == "full" && average.rfind("avg10=", 0) == 0 &&
		    std::istringstream(average.substr(6)) >> full) {
			stats.memory_full_stall_percent = full;
		}
		stats.memory_pressure = stalled >= 20.0  ? MemoryPressure::Critical
		                        : stalled >= 5.0 ? MemoryPressure::Warning
		                                         : MemoryPressure::Normal;
	} else if (total && available && *total != 0) {
		const double free_share = static_cast<double>(*available) / static_cast<double>(*total);
		stats.memory_pressure   = free_share < 0.10   ? MemoryPressure::Critical
		                          : free_share < 0.25 ? MemoryPressure::Warning
		                                              : MemoryPressure::Normal;
	}

	SampleThreads(stats, now);
}

constexpr size_t BUSIEST_THREADS = 6;

} // namespace

struct HostStatsSampler::Impl {
	PlatformState state;
	Counters      last;
	uint32_t      logical_cores = std::max(std::thread::hardware_concurrency(), 1u);
	bool          has_last      = false;
};

HostStatsSampler::HostStatsSampler(): m_impl(std::make_unique<Impl>()) {}

HostStatsSampler::~HostStatsSampler() = default;

void HostStatsSampler::SetGpuLoadWanted(bool wanted) {
	WantGpuLoad(m_impl->state, wanted);
}

HostStats HostStatsSampler::Sample() {
	HostStats stats;
	stats.logical_cores = m_impl->logical_cores;

	Counters now;
	now.wall_ns = Common::SteadyNs();
	SamplePlatform(m_impl->state, stats, now);

	const auto& last    = m_impl->last;
	const auto  elapsed = static_cast<double>(now.wall_ns - last.wall_ns) / 1e9;
	if (m_impl->has_last && elapsed > 0.0) {
		const auto rate = [&](std::optional<uint64_t> current,
		                      std::optional<uint64_t> previous) -> std::optional<double> {
			if (!current || !previous || *current < *previous) {
				return std::nullopt;
			}
			return static_cast<double>(*current - *previous) / elapsed;
		};
		if (const auto cpu = rate(now.process_cpu_ns, last.process_cpu_ns)) {
			stats.process_cpu_percent =
			    std::clamp(*cpu / 1e9 * 100.0 / stats.logical_cores, 0.0, 100.0);
		}
		if (now.system_total && last.system_total && now.system_busy && last.system_busy &&
		    *now.system_total > *last.system_total && *now.system_busy >= *last.system_busy) {
			stats.system_cpu_percent =
			    std::clamp(static_cast<double>(*now.system_busy - *last.system_busy) /
			                   static_cast<double>(*now.system_total - *last.system_total) * 100.0,
			               0.0, 100.0);
		}
		stats.context_switches_per_s = rate(now.context_switches, last.context_switches);
		stats.page_faults_per_s      = rate(now.page_faults, last.page_faults);
		stats.page_ins_per_s         = rate(now.page_ins, last.page_ins);
		stats.disk_read_per_s        = rate(now.disk_read, last.disk_read);
		stats.disk_write_per_s       = rate(now.disk_write, last.disk_write);

		for (const auto& [id, thread]: now.threads) {
			// A thread missing from the last sample started during this interval.
			const auto     previous = last.threads.find(id);
			const uint64_t before   = previous != last.threads.end() ? previous->second.cpu_ns : 0;
			if (thread.cpu_ns < before) {
				continue;
			}
			const double percent =
			    static_cast<double>(thread.cpu_ns - before) / 1e9 / elapsed * 100.0;
			stats.busiest_threads.push_back(
			    {thread.name.empty() ? "thread " + std::to_string(id) : thread.name, percent});
		}
		std::sort(stats.busiest_threads.begin(), stats.busiest_threads.end(),
		          [](const auto& a, const auto& b) { return a.cpu_percent > b.cpu_percent; });
		if (stats.busiest_threads.size() > BUSIEST_THREADS) {
			stats.busiest_threads.resize(BUSIEST_THREADS);
		}
	}
	m_impl->last     = std::move(now);
	m_impl->has_last = true;
	return stats;
}

} // namespace Common
