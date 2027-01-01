#include "common/pkgArchive.h"
#include "common/liveFlags.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#endif
#endif

extern "C" int kyty_kraken_decode_pfs_block(const uint8_t* payload, size_t payload_len,
                                            size_t uncompressed_len, int flags,
                                            size_t first_chunk_comp, uint8_t* out,
                                            size_t out_cap, size_t stop_out);
extern "C" int kyty_kraken_decode_pfs_chunk1(const uint8_t* payload, size_t payload_len,
                                              size_t uncompressed_len, int flags, uint8_t* out,
                                              size_t out_cap, size_t stop_out);

namespace Common {

namespace {

constexpr int64_t kPfsMagic       = 20130315;
constexpr uint64_t kOuterBlockSize = 0x10000;
// A coalesced read touches this many spans at most (like a .zar request's 65 blocks).
constexpr uint32_t kMaxSpanRun = 65;

bool DebugEnabled() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_PKG_DEBUG");
		return v != nullptr && v[0] == '1';
	}();
	return on;
}

struct PkgStats {
	std::atomic<uint64_t> read_calls {0};
	std::atomic<uint64_t> read_bytes {0};
	std::atomic<uint64_t> cache_hits {0};
	std::atomic<uint64_t> cache_misses {0};
	std::atomic<uint64_t> spans_decoded {0};
	std::atomic<uint64_t> decoded_bytes {0};
	std::atomic<uint64_t> decode_ns {0};
	std::atomic<uint64_t> cpu_ns {0};
	std::atomic<uint64_t> io_ns {0};
	std::atomic<uint64_t> wait_ns {0};
	std::atomic<uint64_t> copy_ns {0};
	std::atomic<uint64_t> lock_ns {0};
	std::atomic<uint64_t> minflt {0};
	std::atomic<uint64_t> majflt {0};
	std::atomic<uint64_t> nvcsw {0};
	std::atomic<uint64_t> nivcsw {0};
	std::atomic<uint64_t> req_le_4k {0};
	std::atomic<uint64_t> req_le_16k {0};
	std::atomic<uint64_t> req_le_64k {0};
	std::atomic<uint64_t> req_le_128k {0};
	std::atomic<uint64_t> req_le_256k {0};
	std::atomic<uint64_t> req_gt_256k {0};
	std::atomic<uint64_t> dec_prefix {0};
	std::atomic<uint64_t> dec_chunk1 {0};
	std::atomic<uint64_t> dec_full {0};
	std::atomic<uint64_t> dec_partial {0};
	std::atomic<uint64_t> dec_partial0 {0};
	std::atomic<uint64_t> dec_partial_saved {0};
	std::atomic<uint64_t> dec_reuse {0};
	std::atomic<uint64_t> dec_need_bytes {0};
	std::atomic<uint64_t> wait_calls {0};
	std::atomic<uint64_t> outer_reads {0};
	std::atomic<uint64_t> outer_bytes {0};
	std::atomic<uint64_t> cache_effective_units {0};
	std::atomic<uint64_t> memory_psi_x100 {0};
	std::atomic<uint64_t> mem_available_mb {0};
	std::atomic<uint64_t> prefetch_on {0};
	std::atomic<uint64_t> prefetch_calls {0};
	std::atomic<uint64_t> prefetch_seq {0};
	std::atomic<uint64_t> prefetch_issued {0};
	std::atomic<uint64_t> prefetch_used {0};
	std::atomic<uint64_t> prefetch_bytes {0};
	std::atomic<uint64_t> pool_alloc {0};
	std::atomic<uint64_t> pool_reuse {0};
	std::atomic<uint64_t> pool_destroy {0};
	std::atomic<uint64_t> pool_mmap_ns {0};
	std::atomic<uint64_t> pool_munmap_ns {0};
	std::atomic<int64_t>  last_print_ms {0};
};

PkgStats& Stats() {
	static PkgStats* s = new PkgStats();
	return *s;
}

// ---- per-file diagnostics and optional slow-read trace ----
//
// KYTY_PKG_STATS=1 prints [pkg-files] lines (top files every 5 s, all files
// with calls at exit). KYTY_PKG_TRACE_MS=<ms> prints one [pkg-slow] line for
// every PkgArchive::Read call whose wall time reaches the threshold. Both are
// diagnostics only and do not change decode behavior.
constexpr uint32_t kMaxFileStatsPrint = 12;
constexpr uint32_t kDefaultSlowTraceMax = 20000;

struct PkgFileStat {
	std::string           path;
	std::atomic<uint64_t> calls {0};
	std::atomic<uint64_t> req_bytes {0};
	std::atomic<uint64_t> wall_ns {0};
	std::atomic<uint64_t> cpu_ns {0};
	std::atomic<uint64_t> decode_ns {0};
	std::atomic<uint64_t> decode_cpu_ns {0};
	std::atomic<uint64_t> io_ns {0};
	std::atomic<uint64_t> wait_ns {0};
	std::atomic<uint64_t> copy_ns {0};
	std::atomic<uint64_t> lock_ns {0};
	std::atomic<uint64_t> minflt {0};
	std::atomic<uint64_t> majflt {0};
	std::atomic<uint64_t> nvcsw {0};
	std::atomic<uint64_t> nivcsw {0};
	std::atomic<uint64_t> spans {0};
	std::atomic<uint64_t> cache_hits {0};
	std::atomic<uint64_t> cache_misses {0};
	std::atomic<uint64_t> max_wall_ns {0};
	std::atomic<uint64_t> max_offset {0};
	std::atomic<uint32_t> max_size {0};
	std::atomic<uint32_t> max_result {0};
};

struct PkgFileStatRegistry {
	std::mutex                                      mutex;
	std::vector<std::unique_ptr<PkgFileStat>>       entries;

	PkgFileStat* Add(const std::string& path) {
		std::lock_guard lock(mutex);
		auto stat      = std::make_unique<PkgFileStat>();
		stat->path     = path;
		PkgFileStat* r = stat.get();
		entries.push_back(std::move(stat));
		return r;
	}
};

PkgFileStatRegistry& FileStatRegistry() {
	static auto* registry = new PkgFileStatRegistry();
	return *registry;
}

PkgFileStat* RegisterPkgFileStat(const std::string& path) {
	return FileStatRegistry().Add(path);
}

struct CallTrace {
	uint64_t decode_ns {0};
	uint64_t decode_cpu_ns {0};
	uint64_t io_ns {0};
	uint64_t wait_ns {0};
	uint64_t copy_ns {0};
	uint64_t lock_ns {0};
	uint64_t minflt {0};
	uint64_t majflt {0};
	uint64_t nvcsw {0};
	uint64_t nivcsw {0};
	uint64_t spans {0};
	uint64_t cache_hits {0};
	uint64_t cache_misses {0};
};

struct ThreadUsage {
	uint64_t minflt {0};
	uint64_t majflt {0};
	uint64_t nvcsw {0};
	uint64_t nivcsw {0};
};

ThreadUsage ReadThreadUsage() {
	ThreadUsage u;
#if defined(__linux__)
	struct rusage ru {};
	if (getrusage(RUSAGE_THREAD, &ru) == 0) {
		u.minflt = static_cast<uint64_t>(std::max<long>(0, ru.ru_minflt));
		u.majflt = static_cast<uint64_t>(std::max<long>(0, ru.ru_majflt));
		u.nvcsw  = static_cast<uint64_t>(std::max<long>(0, ru.ru_nvcsw));
		u.nivcsw = static_cast<uint64_t>(std::max<long>(0, ru.ru_nivcsw));
	}
#endif
	return u;
}

thread_local CallTrace* g_call_trace = nullptr;

inline void NoteCallDecode(uint64_t wall_ns, uint64_t cpu_ns) {
	if (g_call_trace != nullptr) {
		g_call_trace->decode_ns += wall_ns;
		g_call_trace->decode_cpu_ns += cpu_ns;
	}
}
inline void NoteCallIo(uint64_t ns) {
	if (g_call_trace != nullptr) {
		g_call_trace->io_ns += ns;
	}
}
inline void NoteCallWait(uint64_t ns) {
	if (g_call_trace != nullptr) {
		g_call_trace->wait_ns += ns;
	}
}
inline void NoteCallCopy(uint64_t ns) {
	if (g_call_trace != nullptr) {
		g_call_trace->copy_ns += ns;
	}
}
inline void NoteCallLock(uint64_t ns) {
	if (g_call_trace != nullptr) {
		g_call_trace->lock_ns += ns;
	}
}
inline void NoteCallSpans(uint64_t n) {
	if (g_call_trace != nullptr) {
		g_call_trace->spans += n;
	}
}
inline void NoteCallCacheHit() {
	if (g_call_trace != nullptr) {
		g_call_trace->cache_hits++;
	}
}
inline void NoteCallCacheMiss() {
	if (g_call_trace != nullptr) {
		g_call_trace->cache_misses++;
	}
}

double PkgTraceThresholdMs() {
	static const double ms = [] {
		const char* v = std::getenv("KYTY_PKG_TRACE_MS");
		if (v == nullptr || *v == '\0') {
			return 0.0;
		}
		char* end = nullptr;
		const double parsed = std::strtod(v, &end);
		if (end == v || parsed <= 0.0) {
			return 0.0;
		}
		return parsed;
	}();
	return ms;
}

uint32_t PkgTraceMax() {
	static const uint32_t max_lines = [] {
		const char* v = std::getenv("KYTY_PKG_TRACE_MAX");
		long n = kDefaultSlowTraceMax;
		if (v != nullptr && *v != '\0') {
			char* end = nullptr;
			const long parsed = std::strtol(v, &end, 10);
			if (end != v && parsed > 0 && parsed <= 1000000) {
				n = parsed;
			}
		}
		return static_cast<uint32_t>(n);
	}();
	return max_lines;
}

void PrintPkgFileStats(const char* where) {
	auto& registry = FileStatRegistry();
	std::vector<PkgFileStat*> rows;
	{
		std::lock_guard lock(registry.mutex);
		for (auto& entry : registry.entries) {
			if (entry->calls.load(std::memory_order_relaxed) != 0) {
				rows.push_back(entry.get());
			}
		}
	}
	if (rows.empty()) {
		return;
	}
	std::sort(rows.begin(), rows.end(), [](const PkgFileStat* a, const PkgFileStat* b) {
		return a->wall_ns.load(std::memory_order_relaxed) > b->wall_ns.load(std::memory_order_relaxed);
	});
	const bool exit_all = std::strcmp(where, "exit") == 0;
	const size_t limit = exit_all ? rows.size() : std::min<size_t>(rows.size(), kMaxFileStatsPrint);
	for (size_t i = 0; i < limit; i++) {
		auto* f = rows[i];
		const uint64_t calls = f->calls.load(std::memory_order_relaxed);
		const uint64_t req = f->req_bytes.load(std::memory_order_relaxed);
		const uint64_t wall = f->wall_ns.load(std::memory_order_relaxed);
		const uint64_t cpu = f->cpu_ns.load(std::memory_order_relaxed);
		const uint64_t dec = f->decode_ns.load(std::memory_order_relaxed);
		const uint64_t dcp = f->decode_cpu_ns.load(std::memory_order_relaxed);
		const uint64_t io = f->io_ns.load(std::memory_order_relaxed);
		const uint64_t wait = f->wait_ns.load(std::memory_order_relaxed);
		const uint64_t copy = f->copy_ns.load(std::memory_order_relaxed);
		const uint64_t lock = f->lock_ns.load(std::memory_order_relaxed);
		const uint64_t minflt = f->minflt.load(std::memory_order_relaxed);
		const uint64_t majflt = f->majflt.load(std::memory_order_relaxed);
		const uint64_t nvcsw = f->nvcsw.load(std::memory_order_relaxed);
		const uint64_t nivcsw = f->nivcsw.load(std::memory_order_relaxed);
		const uint64_t spans = f->spans.load(std::memory_order_relaxed);
		const uint64_t hits = f->cache_hits.load(std::memory_order_relaxed);
		const uint64_t misses = f->cache_misses.load(std::memory_order_relaxed);
		const uint64_t max_wall = f->max_wall_ns.load(std::memory_order_relaxed);
		std::fprintf(stderr,
		             "[pkg-files] %s calls=%llu req_mb=%.2f wall_ms=%.1f cpu_ms=%.1f decode_ms=%.1f decode_cpu_ms=%.1f "
		             "io_ms=%.1f wait_ms=%.1f copy_ms=%.1f lock_ms=%.1f minflt=%llu majflt=%llu nvcsw=%llu nivcsw=%llu "
		             "avg_ms=%.3f max_ms=%.2f max_off=0x%llx max_req_kb=%.1f "
		             "spans=%llu hits=%llu misses=%llu path=%s\n",
		             where, static_cast<unsigned long long>(calls),
		             static_cast<double>(req) / 1.0e6,
		             static_cast<double>(wall) / 1.0e6, static_cast<double>(cpu) / 1.0e6,
		             static_cast<double>(dec) / 1.0e6, static_cast<double>(dcp) / 1.0e6,
		             static_cast<double>(io) / 1.0e6, static_cast<double>(wait) / 1.0e6,
		             static_cast<double>(copy) / 1.0e6, static_cast<double>(lock) / 1.0e6,
		             static_cast<unsigned long long>(minflt), static_cast<unsigned long long>(majflt),
		             static_cast<unsigned long long>(nvcsw), static_cast<unsigned long long>(nivcsw),
		             calls != 0 ? static_cast<double>(wall) / static_cast<double>(calls) / 1.0e6 : 0.0,
		             static_cast<double>(max_wall) / 1.0e6,
		             static_cast<unsigned long long>(f->max_offset.load(std::memory_order_relaxed)),
		             static_cast<double>(f->max_size.load(std::memory_order_relaxed)) / 1024.0,
		             static_cast<unsigned long long>(spans),
		             static_cast<unsigned long long>(hits),
		             static_cast<unsigned long long>(misses), f->path.c_str());
	}
	std::fflush(stderr);
}

void PrintSlowRead(const std::string& path, uint64_t id, uint64_t offset, uint32_t size,
                   uint32_t result, uint64_t wall_ns, uint64_t cpu_ns,
                   const CallTrace& trace) {
	static std::mutex        trace_mutex;
	static std::atomic<uint32_t> trace_lines {0};
	static std::atomic<bool> cap_logged {false};
	const uint32_t line = trace_lines.fetch_add(1, std::memory_order_relaxed);
	const uint32_t max_lines = PkgTraceMax();
	if (line >= max_lines) {
		if (!cap_logged.exchange(true)) {
			std::lock_guard lock(trace_mutex);
			std::fprintf(stderr, "[pkg-slow] trace limit %u reached; further slow calls suppressed (KYTY_PKG_TRACE_MAX)\n",
			             max_lines);
			std::fflush(stderr);
		}
		return;
	}
	const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	                        std::chrono::steady_clock::now().time_since_epoch())
	                        .count();
	std::lock_guard lock(trace_mutex);
	std::fprintf(stderr,
	             "[pkg-slow] %lld ms id=%llu off=0x%llx size=%u got=%u wall=%.3fms cpu=%.3fms decode=%.3fms "
	             "decode_cpu=%.3fms io=%.3fms wait=%.3fms copy=%.3fms lock=%.3fms minflt=%llu majflt=%llu "
	             "nvcsw=%llu nivcsw=%llu spans=%llu hits=%llu misses=%llu path=%s\n",
	             static_cast<long long>(now_ms), static_cast<unsigned long long>(id),
	             static_cast<unsigned long long>(offset), size, result,
	             static_cast<double>(wall_ns) / 1.0e6, static_cast<double>(cpu_ns) / 1.0e6,
	             static_cast<double>(trace.decode_ns) / 1.0e6,
	             static_cast<double>(trace.decode_cpu_ns) / 1.0e6,
	             static_cast<double>(trace.io_ns) / 1.0e6,
	             static_cast<double>(trace.wait_ns) / 1.0e6,
	             static_cast<double>(trace.copy_ns) / 1.0e6,
	             static_cast<double>(trace.lock_ns) / 1.0e6,
	             static_cast<unsigned long long>(trace.minflt),
	             static_cast<unsigned long long>(trace.majflt),
	             static_cast<unsigned long long>(trace.nvcsw),
	             static_cast<unsigned long long>(trace.nivcsw),
	             static_cast<unsigned long long>(trace.spans),
	             static_cast<unsigned long long>(trace.cache_hits),
	             static_cast<unsigned long long>(trace.cache_misses), path.c_str());
	std::fflush(stderr);
}

void PrintStats(const char* where) {
	const auto& s = Stats();
	const double decode_ms = static_cast<double>(s.decode_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double cpu_ms    = static_cast<double>(s.cpu_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double io_ms     = static_cast<double>(s.io_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double wait_ms   = static_cast<double>(s.wait_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double copy_ms   = static_cast<double>(s.copy_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double lock_ms   = static_cast<double>(s.lock_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double pool_mmap_ms   = static_cast<double>(s.pool_mmap_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double pool_munmap_ms = static_cast<double>(s.pool_munmap_ns.load(std::memory_order_relaxed)) / 1.0e6;
	const double cache_mb  = static_cast<double>(s.cache_effective_units.load(std::memory_order_relaxed)) *
	                         0x20000ULL / (1024.0 * 1024.0);
	const double psi       = static_cast<double>(s.memory_psi_x100.load(std::memory_order_relaxed)) / 100.0;
	const uint64_t avail_mb = s.mem_available_mb.load(std::memory_order_relaxed);
	std::fprintf(stderr,
	             "[pkg-stats] %s read_calls=%llu read_bytes=%llu cache_hits=%llu "
	             "cache_misses=%llu spans_decoded=%llu decoded_bytes=%llu decode_ms=%.1f "
	             "cpu_ms=%.1f io_ms=%.1f wait_ms=%.1f copy_ms=%.1f lock_ms=%.1f "
	             "minflt=%llu majflt=%llu nvcsw=%llu nivcsw=%llu outer_reads=%llu outer_bytes=%llu "
	             "pool_alloc=%llu pool_reuse=%llu pool_destroy=%llu pool_mmap_ms=%.1f pool_munmap_ms=%.1f cache_mb=%.0f "
	             "psi=%.2f avail_mb=%llu pf=%llu pf_calls=%llu pf_seq=%llu pf_issued=%llu pf_used=%llu pf_bytes=%llu "
	             "dec_prefix=%llu dec_chunk1=%llu dec_full=%llu dec_partial=%llu dec_partial0=%llu dec_partial_saved=%llu dec_reuse=%llu dec_need=%llu wait_calls=%llu "
	             "req_le4k=%llu req_le16k=%llu req_le64k=%llu req_le128k=%llu req_le256k=%llu req_gt256k=%llu\n",
	             where,
	             static_cast<unsigned long long>(s.read_calls.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.read_bytes.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.cache_hits.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.cache_misses.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.spans_decoded.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.decoded_bytes.load(std::memory_order_relaxed)),
	             decode_ms, cpu_ms, io_ms, wait_ms, copy_ms, lock_ms,
	             static_cast<unsigned long long>(s.minflt.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.majflt.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.nvcsw.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.nivcsw.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.outer_reads.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.outer_bytes.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.pool_alloc.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.pool_reuse.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.pool_destroy.load(std::memory_order_relaxed)),
	             pool_mmap_ms, pool_munmap_ms,
	             cache_mb, psi, static_cast<unsigned long long>(avail_mb),
	             static_cast<unsigned long long>(s.prefetch_on.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.prefetch_calls.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.prefetch_seq.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.prefetch_issued.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.prefetch_used.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.prefetch_bytes.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_prefix.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_chunk1.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_full.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_partial.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_partial0.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_partial_saved.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_reuse.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.dec_need_bytes.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.wait_calls.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_le_4k.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_le_16k.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_le_64k.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_le_128k.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_le_256k.load(std::memory_order_relaxed)),
	             static_cast<unsigned long long>(s.req_gt_256k.load(std::memory_order_relaxed)));
	std::fflush(stderr);
}

bool StatsEnabled() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_PKG_STATS");
		const bool  e = v != nullptr && v[0] == '1';
		if (e) {
			std::atexit([] { PrintStats("exit"); });
			std::at_quick_exit([] { PrintStats("exit"); });
		}
		return e;
	}();
	return on;
}

bool TimingEnabled() {
	static const bool on = [] {
		const bool stats = StatsEnabled();
		const bool trace = PkgTraceThresholdMs() > 0.0;
		if (stats || trace) {
			std::atexit([] { PrintPkgFileStats("exit"); });
			std::at_quick_exit([] { PrintPkgFileStats("exit"); });
		}
		return stats || trace;
	}();
	return on;
}

// KYTY_PKG_REQUEST_TRACE=<file>: every PkgArchive::Read as a 24-byte record (offset, size, file id, ms since the first),
// to be replayed against the same package by tools/pkg_replay.cpp. The file is written anew each run.
void TraceRequest(uint64_t id, uint64_t offset, uint32_t size) {
	static std::FILE* const file = [] {
		const char* path = std::getenv("KYTY_PKG_REQUEST_TRACE");
		std::FILE*  f    = path != nullptr && *path != '\0' ? std::fopen(path, "wb") : nullptr;
		if (f != nullptr) {
			std::setvbuf(f, nullptr, _IOFBF, 1u << 20u);
		}
		return f;
	}();
	if (file == nullptr) {
		return;
	}
	static const auto flush = [] { std::fflush(file); };
	static const int  once  = [] { return std::atexit(flush) + std::at_quick_exit(flush); }();
	(void)once;
	static const auto start = std::chrono::steady_clock::now();
	const struct {
		uint64_t offset;
		uint32_t size, id, ms, zero;
	} record {offset, size, static_cast<uint32_t>(id),
	          static_cast<uint32_t>(
	              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()),
	          0};
	std::fwrite(&record, sizeof(record), 1, file); // one record per call: stdio keeps them whole between threads
}

void StatsMaybePrint() {
	if (!StatsEnabled()) {
		return;
	}
	const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	                        std::chrono::steady_clock::now().time_since_epoch())
	                        .count();
	auto&    s    = Stats();
	int64_t  last = s.last_print_ms.load(std::memory_order_relaxed);
	if (now_ms - last < 5000) {
		return;
	}
	if (s.last_print_ms.compare_exchange_strong(last, now_ms)) {
		PrintStats("periodic");
		PrintPkgFileStats("periodic");
	}
}

uint64_t ThreadCpuNowNs() {
#if defined(__linux__)
	struct timespec t {};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
#else
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
#endif
}

bool EnvFlag(const char* name, bool fallback) {
	const char* v = std::getenv(name);
	if (v == nullptr || *v == '\0') {
		return fallback;
	}
	return v[0] != '0';
}

size_t ParseCacheCapacity() {
	// KYTY_PKG_CACHE_MB: decoded span cache in MiB (default 512, 16..4096).
	long mb = 512;
	if (const char* v = std::getenv("KYTY_PKG_CACHE_MB"); v != nullptr && *v != '\0') {
		char* end = nullptr;
		errno     = 0;
		const long parsed = std::strtol(v, &end, 10);
		if (errno == 0 && end != v && *end == '\0' && parsed >= 16 && parsed <= 4096) {
			mb = parsed;
		} else if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] invalid KYTY_PKG_CACHE_MB='%s', using %ld\n", v, mb);
		}
	}
	// Capacity is accounted in 128 KiB units so a cached span prefix (128 KiB) uses half
	// the budget of a full 256 KiB span.
	return std::max<size_t>(1, static_cast<size_t>(mb) * 1024ULL * 1024ULL / 0x20000ULL);
}

size_t ParsePartialStep() {
	// KYTY_PKG_PARTIAL_STEP_KB: decoded-output granularity for partial span decodes
	// (default 32 KiB; 0 disables partial output and decodes whole chunks).
	long kb = 32;
	if (const char* v = std::getenv("KYTY_PKG_PARTIAL_STEP_KB"); v != nullptr && *v != '\0') {
		char* end = nullptr;
		errno     = 0;
		const long parsed = std::strtol(v, &end, 10);
		if (errno == 0 && end != v && *end == '\0' && parsed >= 0 && parsed <= 128) {
			kb = parsed;
		}
	}
	return static_cast<size_t>(kb) * 1024ULL;
}

int ParsePartialChunk0() {
	// KYTY_PKG_PARTIAL_CHUNK0: partial phase-2 output for a chunk-0-only request.
	// Default "auto" enables it per file only when that file's spans show low reuse
	// (shortened chunk-0 cache entries otherwise cause phase-1 re-decodes); 1 forces
	// it on for every file, 0 disables it.
	const char* v = std::getenv("KYTY_PKG_PARTIAL_CHUNK0");
	if (v == nullptr || *v == '\0' || std::strcmp(v, "auto") == 0) {
		return 2;
	}
	return v[0] == '0' ? 0 : 1;
}

size_t ParsePrefetchSpans() {
	// KYTY_PKG_PREFETCH_SPANS: contiguous spans fetched by one readahead advise
	// after a detected sequential span access (default 1, 1..8).
	long n = 1;
	if (const char* v = std::getenv("KYTY_PKG_PREFETCH_SPANS"); v != nullptr && *v != '\0') {
		char* end = nullptr;
		errno     = 0;
		const long parsed = std::strtol(v, &end, 10);
		if (errno == 0 && end != v && *end == '\0' && parsed >= 1 && parsed <= 8) {
			n = parsed;
		}
	}
	return static_cast<size_t>(n);
}

double ParsePrefetchPsi() {
	// KYTY_PKG_PREFETCH_PSI: allow readahead while /proc/pressure/memory some
	// avg10 is below this percentage (default 5.0; negative ignores PSI and uses
	// MemAvailable only).
	double threshold = 5.0;
	if (const char* v = std::getenv("KYTY_PKG_PREFETCH_PSI"); v != nullptr && *v != '\0') {
		char* end = nullptr;
		errno     = 0;
		const double parsed = std::strtod(v, &end);
		if (errno == 0 && end != v && *end == '\0' && parsed >= -1.0 && parsed <= 100.0) {
			threshold = parsed;
		}
	}
	return threshold;
}

template <typename T>
T LoadLe(const uint8_t* p) {
	T v {};
	std::memcpy(&v, p, sizeof(T));
	return v;
}

template <typename T>
T LoadBe(const uint8_t* p) {
	uint64_t v = 0;
	for (size_t i = 0; i < sizeof(T); i++) {
		v = (v << 8) | p[i];
	}
	return static_cast<T>(v);
}

struct FileIo {
#if defined(_WIN32)
	FILE*      f = nullptr;
	std::mutex m;
#else
	int fd = -1;
#endif

	~FileIo() {
#if defined(_WIN32)
		if (f != nullptr) {
			std::fclose(f);
		}
#else
		if (fd >= 0) {
			::close(fd);
		}
#endif
	}

	bool Open(const std::filesystem::path& path) {
#if defined(_WIN32)
		f = _wfopen(path.c_str(), L"rb");
		return f != nullptr;
#else
		fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
#if defined(__linux__)
		// Reads are compressed spans at scattered offsets. The kernel's read-ahead would fetch bytes nobody asks
		// for from the slow link; KYTY_PKG_READAHEAD=1 keeps it.
		if (fd >= 0 && !EnvFlag("KYTY_PKG_READAHEAD", false)) {
			::posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
		}
#endif
		return fd >= 0;
#endif
	}

	bool Size(int64_t* out) {
#if defined(_WIN32)
		std::lock_guard lock(m);
		if (_fseeki64(f, 0, SEEK_END) != 0) {
			return false;
		}
		*out = _ftelli64(f);
		return *out >= 0;
#else
		struct stat st {};
		if (::fstat(fd, &st) != 0) {
			return false;
		}
		*out = static_cast<int64_t>(st.st_size);
		return *out >= 0;
#endif
	}

	bool Read(uint64_t offset, void* dst, size_t size) {
#if defined(_WIN32)
		std::lock_guard lock(m);
		if (_fseeki64(f, static_cast<__int64>(offset), SEEK_SET) != 0) {
			return false;
		}
		auto* p = static_cast<uint8_t*>(dst);
		while (size > 0) {
			const size_t got = std::fread(p, 1, size, f);
			if (got == 0) {
				return false;
			}
			p += got;
			size -= got;
		}
		return true;
#else
		auto* p = static_cast<uint8_t*>(dst);
		while (size > 0) {
			ssize_t got;
			do {
				got = ::pread(fd, p, size, static_cast<off_t>(offset));
			} while (got < 0 && errno == EINTR);
			if (got <= 0) {
				return false;
			}
			p += got;
			offset += static_cast<uint64_t>(got);
			size -= static_cast<size_t>(got);
		}
		return true;
#endif
	}
};

std::string NormalizePath(std::string_view member) {
	std::string out;
	out.reserve(member.size());
	size_t i = 0;
	while (i < member.size() && (member[i] == '/' || member[i] == '\\')) {
		i++;
	}
	bool prev_slash = false;
	for (; i < member.size(); i++) {
		char c = member[i];
		if (c == '\\') {
			c = '/';
		}
		if (c == '/') {
			if (!prev_slash && !out.empty()) {
				out.push_back('/');
				prev_slash = true;
			}
			continue;
		}
		out.push_back(c);
		prev_slash = false;
	}
	while (!out.empty() && out.back() == '/') {
		out.pop_back();
	}
	return out;
}

struct PfsHeader {
	int64_t  version            = 0;
	int64_t  magic              = 0;
	uint16_t mode               = 0;
	uint32_t block_size         = 0;
	int64_t  dinode_count       = 0;
	int64_t  ndblock            = 0;
	int64_t  dinode_block_count = 0;
	int64_t  inode_block_start  = 0;
	uint8_t  seed[16] {};
};

struct Dinode {
	uint16_t mode        = 0;
	uint16_t nlink       = 0;
	uint32_t flags       = 0;
	int64_t  size        = 0;
	int64_t  size_comp   = 0;
	uint32_t blocks      = 0;
	int64_t  data_offset = 0;
	int64_t  db[12] {};
	int64_t  ib[5] {};
};

enum class DinodeKind { D32, S32, S64, Ppr };

size_t DinodeSize(DinodeKind kind) {
	switch (kind) {
		case DinodeKind::Ppr: return 0xA8;
		case DinodeKind::D32: return 0xA8;
		case DinodeKind::S32: return 0x2C8;
		case DinodeKind::S64: return 0x310;
	}
	return 0xA8;
}

DinodeKind KindFromMode(uint16_t mode) {
	if ((mode & 0x10) != 0) {
		return DinodeKind::Ppr;
	}
	if ((mode & 0x1) != 0) {
		return (mode & 0x2) != 0 ? DinodeKind::S64 : DinodeKind::S32;
	}
	return DinodeKind::D32;
}

bool ParsePfsHeader(const uint8_t* b, PfsHeader* h) {
	h->version            = LoadLe<int64_t>(b + 0x00);
	h->magic              = LoadLe<int64_t>(b + 0x08);
	h->mode               = LoadLe<uint16_t>(b + 0x1C);
	h->block_size         = LoadLe<uint32_t>(b + 0x20);
	h->dinode_count       = LoadLe<int64_t>(b + 0x30);
	h->ndblock            = LoadLe<int64_t>(b + 0x38);
	h->dinode_block_count = LoadLe<int64_t>(b + 0x40);
	h->inode_block_start  = LoadLe<int64_t>(b + 0xD8);
	std::memcpy(h->seed, b + 0x370, 16);
	return h->version == 2 && h->magic == kPfsMagic && h->block_size >= 0x1000 &&
	       h->block_size <= 0x100000 && h->dinode_count > 0 && h->dinode_count < 10000000;
}

Dinode ParseDinode(const uint8_t* e, DinodeKind kind) {
	Dinode d;
	d.mode      = LoadLe<uint16_t>(e + 0x00);
	d.nlink     = LoadLe<uint16_t>(e + 0x02);
	d.flags     = LoadLe<uint32_t>(e + 0x04);
	d.size      = LoadLe<int64_t>(e + 0x08);
	d.size_comp = LoadLe<int64_t>(e + 0x10);
	if (kind == DinodeKind::Ppr) {
		d.data_offset = LoadLe<int64_t>(e + 0x60);
		d.blocks      = d.size > 0 ? static_cast<uint32_t>((d.size + 0xFFFF) / 0x10000) : 1;
		return d;
	}
	d.blocks = LoadLe<uint32_t>(e + 0x60);
	if (kind == DinodeKind::D32) {
		for (int i = 0; i < 12; i++) {
			d.db[i] = LoadLe<int32_t>(e + 0x64 + i * 4);
		}
		for (int i = 0; i < 5; i++) {
			d.ib[i] = LoadLe<int32_t>(e + 0x94 + i * 4);
		}
	} else if (kind == DinodeKind::S32) {
		for (int i = 0; i < 12; i++) {
			d.db[i] = LoadLe<int32_t>(e + 0x64 + i * 36 + 32);
		}
		for (int i = 0; i < 5; i++) {
			d.ib[i] = LoadLe<int32_t>(e + 0x64 + 12 * 36 + i * 36 + 32);
		}
	} else {
		for (int i = 0; i < 12; i++) {
			d.db[i] = LoadLe<int64_t>(e + 0x68 + i * 40 + 32);
		}
		for (int i = 0; i < 5; i++) {
			d.ib[i] = LoadLe<int64_t>(e + 0x68 + 12 * 40 + i * 40 + 32);
		}
	}
	return d;
}

struct PfsFile {
	uint32_t              block_size  = 0x10000;
	bool                  contiguous  = true;
	uint32_t              start_block = 0;
	std::vector<uint32_t> blocks;
	uint64_t              stored_size = 0;
	bool                  compressed  = false;
	uint32_t              inode_flags = 0;
};

struct NapsFileOffset {
	uint64_t offset = 0;
	uint8_t  type   = 0;
};

struct NapsCblock {
	bool     is_run         = false;
	bool     is_terminal    = false;
	uint32_t coff_mod       = 0;
	uint32_t uoff_start     = 0;
	uint32_t clen_even_m1   = 0;
	uint8_t  even           = 0;
	uint8_t  odd            = 0;
	uint8_t  kde            = 0;
	uint8_t  shuffle        = 0;
	uint32_t coff_end_mod   = 0;
	uint32_t tweak_idx      = 0;
	uint8_t  key_table_idx  = 0;
	uint32_t coff_start_256k = 0;
};

struct NapsSpan {
	uint32_t index               = 0;
	uint32_t file_index          = 0;
	uint64_t compressed_offset   = 0;
	uint32_t compressed_length   = 0;
	uint32_t first_chunk_comp    = 0;
	uint64_t uncompressed_offset = 0;
	uint32_t uncompressed_length = 0;
	uint8_t  even                = 0;
	uint8_t  odd                 = 0;
	uint8_t  kde                 = 0;
	uint8_t  shuffle             = 0;
};

struct NapsFile {
	uint64_t offset = 0;
	uint64_t length = 0;
	uint8_t  type   = 0;
};

int32_t Delta18(uint32_t next, uint32_t prev) {
	int32_t diff = static_cast<int32_t>(next) - static_cast<int32_t>(prev);
	if (diff <= 0) {
		diff += 262144;
	}
	return diff;
}

uint64_t AlignUp8(uint64_t v) {
	return (v + 7ULL) & ~7ULL;
}

std::string LowerAscii(std::string_view s) {
	std::string out(s);
	for (char& c : out) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return out;
}

struct NodeRef {
	bool     is_file = false;
	uint64_t size    = 0;
	uint64_t id      = 0;
};

struct StoredFile {
	enum class Kind { Inner, Cnt };
	Kind     kind        = Kind::Inner;
	uint64_t size        = 0;
	uint64_t offset      = 0;
	uint32_t inode_flags = 0;
	bool     compressed  = false;
};

bool StatsEnabled();

// Decoded span buffers live in two fixed size classes (the first 128 KiB chunk and a full
// 256 KiB span). They are mapped directly and recycled through a small pool instead of going
// through malloc: freeing a span on a different decoder thread used to leave 256 KiB chunks
// stranded in glibc's per-thread arenas, so RSS grew to roughly twice the configured decoded
// cache and pushed the game into direct reclaim (PSI "Waiting on memory"). Recycled buffers
// are cleared before reuse; a partial decode leaves the unused tail deterministic.
class SpanBufferPool {
public:
	static constexpr size_t kChunk = 0x20000;
	static constexpr size_t kSpan  = 0x40000;
	// More than the concurrent decode count: with 16 the steady 512 MiB cache churned ~54.7k
	// mmap and ~52.2k munmap calls in a 324 s run (13.2 s wall plus page faults) as bursts of
	// evictions overflowed the free list and the next decodes re-mapped buffers. 64 is at most
	// 32 MiB of free buffers (24 MiB more than 16) and keeps the burst on the reuse path.
	static constexpr size_t kMaxFree = 64;

	static SpanBufferPool& Instance() {
		static SpanBufferPool* pool = new SpanBufferPool();
		return *pool;
	}

	uint8_t* Acquire(size_t capacity) {
		auto&    list   = capacity == kChunk ? free_chunk : free_span;
		uint8_t* reuse  = nullptr;
		{
			const bool track = g_call_trace != nullptr;
			const auto t0 = track ? std::chrono::steady_clock::now()
			                      : std::chrono::steady_clock::time_point {};
			std::lock_guard lock(mutex);
			if (track) {
				NoteCallLock(static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - t0)
				        .count()));
			}
			if (!list.empty()) {
				reuse = list.back();
				list.pop_back();
			}
		}
		if (reuse != nullptr) {
			std::memset(reuse, 0, capacity);
			if (StatsEnabled()) {
				Stats().pool_reuse.fetch_add(1, std::memory_order_relaxed);
			}
			return reuse;
		}
		return Alloc(capacity);
	}

	void Release(uint8_t* p, size_t capacity) {
		if (p == nullptr) {
			return;
		}
		auto& list = capacity == kChunk ? free_chunk : free_span;
		bool  discard = false;
		{
			const bool track = g_call_trace != nullptr;
			const auto t0 = track ? std::chrono::steady_clock::now()
			                      : std::chrono::steady_clock::time_point {};
			std::lock_guard lock(mutex);
			if (track) {
				NoteCallLock(static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - t0)
				        .count()));
			}
			if (list.size() < kMaxFree) {
				list.push_back(p);
			} else {
				discard = true;
			}
		}
		if (discard) {
			if (StatsEnabled()) {
				Stats().pool_destroy.fetch_add(1, std::memory_order_relaxed);
			}
			Dealloc(p, capacity);
		}
	}

	void Trim() {
		std::vector<uint8_t*> chunk, span;
		{
			const bool track = g_call_trace != nullptr;
			const auto t0 = track ? std::chrono::steady_clock::now()
			                      : std::chrono::steady_clock::time_point {};
			std::lock_guard lock(mutex);
			if (track) {
				NoteCallLock(static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - t0)
				        .count()));
			}
			chunk.swap(free_chunk);
			span.swap(free_span);
		}
		for (uint8_t* p : chunk) {
			Dealloc(p, kChunk);
		}
		for (uint8_t* p : span) {
			Dealloc(p, kSpan);
		}
	}

private:
	static uint8_t* Alloc(size_t capacity) {
#if defined(__unix__) || defined(__APPLE__)
		const bool stat = StatsEnabled();
		const auto t0 = stat ? std::chrono::steady_clock::now()
		                     : std::chrono::steady_clock::time_point {};
		void* p = ::mmap(nullptr, capacity, PROT_READ | PROT_WRITE,
		                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (stat) {
			Stats().pool_alloc.fetch_add(1, std::memory_order_relaxed);
			Stats().pool_mmap_ns.fetch_add(static_cast<uint64_t>(
			    std::chrono::duration_cast<std::chrono::nanoseconds>(
			        std::chrono::steady_clock::now() - t0)
			        .count()), std::memory_order_relaxed);
		}
		if (p == MAP_FAILED) {
			return nullptr;
		}
		return static_cast<uint8_t*>(p);
#else
		return new (std::nothrow) uint8_t[capacity]();
#endif
	}

	static void Dealloc(uint8_t* p, size_t capacity) {
#if defined(__unix__) || defined(__APPLE__)
		const bool stat = StatsEnabled();
		const auto t0 = stat ? std::chrono::steady_clock::now()
		                     : std::chrono::steady_clock::time_point {};
		::munmap(p, capacity);
		if (stat) {
			Stats().pool_munmap_ns.fetch_add(static_cast<uint64_t>(
			    std::chrono::duration_cast<std::chrono::nanoseconds>(
			        std::chrono::steady_clock::now() - t0)
			        .count()), std::memory_order_relaxed);
		}
#else
		(void)capacity;
		delete[] p;
#endif
	}

	std::mutex            mutex;
	std::vector<uint8_t*> free_chunk;
	std::vector<uint8_t*> free_span;
};

struct SpanBuffer {
	uint8_t* bytes    = nullptr;
	size_t   size     = 0;
	size_t   capacity = 0;

	SpanBuffer() = default;
	explicit SpanBuffer(size_t n) { Resize(n); }
	SpanBuffer(const SpanBuffer&)            = delete;
	SpanBuffer& operator=(const SpanBuffer&) = delete;
	SpanBuffer(SpanBuffer&& other) noexcept {
		*this = std::move(other);
	}
	SpanBuffer& operator=(SpanBuffer&& other) noexcept {
		if (this != &other) {
			Clear();
			bytes    = other.bytes;
			size     = other.size;
			capacity = other.capacity;
			other.bytes    = nullptr;
			other.size     = 0;
			other.capacity = 0;
		}
		return *this;
	}
	~SpanBuffer() { Clear(); }

	bool Resize(size_t n) {
		if (n == 0) {
			Clear();
			return true;
		}
		const size_t need = n <= SpanBufferPool::kChunk ? SpanBufferPool::kChunk : SpanBufferPool::kSpan;
		if (bytes == nullptr || capacity != need) {
			Clear();
			uint8_t* p = SpanBufferPool::Instance().Acquire(need);
			if (p == nullptr) {
				return false;
			}
			bytes    = p;
			capacity = need;
		} else {
			std::memset(bytes, 0, capacity);
		}
		size = n;
		return true;
	}
	void Clear() {
		if (bytes != nullptr) {
			SpanBufferPool::Instance().Release(bytes, capacity);
			bytes    = nullptr;
			capacity = 0;
		}
		size = 0;
	}
	// A partial decode allocates the whole chunk/span buffer but marks only the prefix
	// that was actually decoded as valid.
	void SetLength(size_t n) {
		if (n <= capacity) {
			size = n;
		}
	}
	uint8_t*       data() { return bytes; }
	const uint8_t* data() const { return bytes; }
	size_t         length() const { return size; }
};

// Per-thread read/decode scratch vectors keep their allocation across calls, but release it
// when a large request grows them past a bounded retention size. APR workers are long-lived,
// so an unbounded thread_local vector would stay resident for the process lifetime.
constexpr size_t kThreadStoredKeep = SpanBufferPool::kSpan;
constexpr size_t kThreadInputKeep  = 4 * SpanBufferPool::kSpan;

void TrimThreadBuffer(std::vector<uint8_t>& buffer, size_t keep_capacity) {
	if (buffer.capacity() > keep_capacity) {
		std::vector<uint8_t>().swap(buffer);
	}
}

struct ThreadBufferTrim {
	std::vector<uint8_t>& buffer;
	size_t                keep;
	~ThreadBufferTrim() { TrimThreadBuffer(buffer, keep); }
};


} // namespace

#if defined(__linux__)
uint64_t ReadMemAvailableKb() {
	int fd = ::open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return 0;
	}
	char    buf[1024];
	ssize_t got;
	do {
		got = ::read(fd, buf, sizeof(buf) - 1);
	} while (got < 0 && errno == EINTR);
	::close(fd);
	if (got <= 0) {
		return 0;
	}
	buf[got] = '\0';
	const char* p = std::strstr(buf, "MemAvailable:");
	if (p == nullptr) {
		return 0;
	}
	p += 13;
	while (*p == ' ' || *p == '\t') {
		p++;
	}
	return std::strtoull(p, nullptr, 10);
}
#else
uint64_t ReadMemAvailableKb() {
	return 0;
}
#endif

#if defined(__linux__)
double ReadMemoryPressureSomeAvg10() {
	int fd = ::open("/proc/pressure/memory", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return 0.0;
	}
	char    buf[256];
	ssize_t got;
	do {
		got = ::read(fd, buf, sizeof(buf) - 1);
	} while (got < 0 && errno == EINTR);
	::close(fd);
	if (got <= 0) {
		return 0.0;
	}
	buf[got] = '\0';
	const char* p = std::strstr(buf, "some ");
	if (p == nullptr) {
		return 0.0;
	}
	const char* a = std::strstr(p, "avg10=");
	if (a == nullptr) {
		return 0.0;
	}
	return std::strtod(a + 6, nullptr);
}
#else
double ReadMemoryPressureSomeAvg10() {
	return 0.0;
}
#endif

struct PkgArchive::Impl {
	FileIo io;

	uint64_t   outer_pfs_off = 0;
	PfsHeader  outer_hdr;
	PfsFile    pfs_image_file;
	PfsFile    naps_file;

	std::vector<NapsFileOffset> fidx;
	std::vector<std::array<uint8_t, 10>> u2c;
	std::vector<NapsCblock> cbi;
	std::vector<NapsSpan> spans;
	std::vector<NapsFile> ident_files;
	uint64_t total_uncompressed = 0;

	uint64_t cnt_offset      = 0;
	uint64_t inner_sb_offset = 0;
	uint32_t inner_block_size = 0x10000;
	DinodeKind inner_kind     = DinodeKind::Ppr;
	std::vector<Dinode> inner_dinodes;

	std::unordered_map<std::string, NodeRef> nodes;
	std::unordered_map<std::string, std::string> lower_paths;
	std::vector<StoredFile> files;
	std::vector<PkgFileStat*> file_stats;

	struct CacheEntry {
		uint32_t                            index = 0;
		size_t                              units = 0;
		std::shared_ptr<const SpanBuffer>   data;
	};
	struct FileReuse {
		std::atomic<uint32_t> hits {0};
		std::atomic<uint32_t> misses {0};
		std::atomic<uint8_t>  partial {0};
	};
	struct CacheRef {
		std::list<CacheEntry>::iterator it;
		bool                            hot = false;
	};
	struct Inflight {
		std::promise<std::shared_ptr<const SpanBuffer>> promise;
		std::shared_future<std::shared_ptr<const SpanBuffer>> future;
		Inflight(): future(promise.get_future().share()) {}
	};
	std::mutex                                            cache_mutex;
	// Scan-resistant two-segment LRU: new spans enter the probation (cold) list;
	// a second hit promotes them to the protected (hot) list. One-pass streamed
	// terrain/prop spans then cannot evict the reused level/pack/anim spans.
	std::list<CacheEntry>                                 cache_cold;
	std::list<CacheEntry>                                 cache_hot;
	std::unordered_map<uint32_t, CacheRef>                cache_map;
	std::unordered_map<uint32_t, std::shared_ptr<Inflight>> inflight;
	size_t                                                cache_capacity  = ParseCacheCapacity();
	size_t                                                cache_units     = 0;
	size_t                                                cache_hot_units = 0;
	size_t                                                cache_effective = cache_capacity;
	bool                                                  cache_2q        = EnvFlag("KYTY_PKG_CACHE_2Q", true);
	int64_t                                                        last_pressure_ms = 0;
	int64_t                                                        low_pressure_since_ms = 0;
	bool                                                           cache_adaptive = true;
	bool                                                           coalesce       = true;
	bool                                                           one_read       = true;
	bool                                                           prefix_decode  = true;
	int                                                            partial_chunk0 = ParsePartialChunk0();
	std::unique_ptr<FileReuse[]>                                   reuse_stats;
	size_t                                                         reuse_stat_count = 0;
	bool                                                           prefetch       = true;
	size_t                                                         partial_step   = ParsePartialStep();
	size_t                                                         prefetch_spans = ParsePrefetchSpans();
	double                                                         prefetch_psi   = ParsePrefetchPsi();
	std::mutex                                                     pf_mutex;
	// A small global ring of recent span indices (not one ring per file):
	// per-file rings saturated small files and misread scattered accesses there
	// as sequential, doubling prefetch traffic for little reuse. Span indices are
	// globally unique, so the global ring only sees genuinely nearby accesses
	// across worker threads. pf_file_last still deduplicates repeated reads of
	// the same span (for example a miss followed by a cache hit).
	std::array<uint32_t, 64>                                       pf_recent {};
	uint32_t                                                       pf_recent_pos = 0;
	std::unique_ptr<uint32_t[]>                                    pf_file_last;
	std::array<uint32_t, 512>                                      pf_sent {};
	uint32_t                                                       pf_sent_pos = 0;
	std::atomic<bool>                                              prefetch_allowed {true};

	bool ReadAt(uint64_t offset, void* dst, size_t size) {
		if (TimingEnabled()) {
			Stats().outer_reads.fetch_add(1, std::memory_order_relaxed);
			Stats().outer_bytes.fetch_add(size, std::memory_order_relaxed);
			const auto t0 = std::chrono::steady_clock::now();
			const bool ok = io.Read(offset, dst, size);
			const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
			                    std::chrono::steady_clock::now() - t0)
			                    .count();
			Stats().io_ns.fetch_add(static_cast<uint64_t>(ns), std::memory_order_relaxed);
			NoteCallIo(static_cast<uint64_t>(ns));
			return ok;
		}
		return io.Read(offset, dst, size);
	}

	// ---- outer PFS ----

	bool ReadOuterFile(const PfsFile& f, uint64_t offset, void* dst, size_t size) {
		if (offset > f.stored_size || size > f.stored_size - offset) {
			return false;
		}
		auto* out = static_cast<uint8_t*>(dst);
		if (f.contiguous) {
			return ReadAt(outer_pfs_off +
			                  static_cast<uint64_t>(f.start_block) * f.block_size + offset,
			              out, size);
		}
		while (size > 0) {
			const uint64_t block_idx = offset / f.block_size;
			const uint64_t in_block  = offset % f.block_size;
			if (block_idx >= f.blocks.size()) {
				return false;
			}
			const uint64_t phys = f.blocks[block_idx];
			size_t         chunk = static_cast<size_t>(
			    std::min<uint64_t>(size, f.block_size - in_block));
			// Join blocks that follow in the outer PFS as well: one pread for a run.
			uint64_t next_block = block_idx + 1;
			uint64_t next_phys  = phys + 1;
			while (chunk < size && next_block < f.blocks.size() &&
			       f.blocks[next_block] == next_phys) {
				const size_t more = static_cast<size_t>(
				    std::min<uint64_t>(size - chunk, f.block_size));
				chunk += more;
				next_block++;
				next_phys++;
				if (more < f.block_size) {
					break;
				}
			}
			if (!ReadAt(outer_pfs_off + phys * f.block_size + in_block, out, chunk)) {
				return false;
			}
			out += chunk;
			offset += chunk;
			size -= chunk;
		}
		return true;
	}

	bool ResolveOuterBlocks(const Dinode& d, bool is_signed, std::vector<uint32_t>* out) {
		out->clear();
		out->reserve(static_cast<size_t>(d.blocks));
		const uint32_t direct = std::min<uint32_t>(d.blocks, is_signed ? 12 : 12);
		for (uint32_t i = 0; i < direct; i++) {
			if (d.db[i] < 0) {
				return false;
			}
			out->push_back(static_cast<uint32_t>(d.db[i]));
		}
		uint64_t remaining = d.blocks > direct ? d.blocks - direct : 0;
		auto read_map = [&](uint64_t map_block, std::vector<uint32_t>* vals) -> bool {
			std::vector<uint8_t> buf(outer_hdr.block_size);
			if (!ReadAt(outer_pfs_off + map_block * outer_hdr.block_size, buf.data(),
			            buf.size())) {
				return false;
			}
			vals->clear();
			const uint32_t n = outer_hdr.block_size / 36;
			vals->reserve(n);
			for (uint32_t i = 0; i < n; i++) {
				vals->push_back(LoadLe<uint32_t>(buf.data() + i * 36 + 32));
			}
			return true;
		};
		std::function<bool(uint64_t, int)> rec = [&](uint64_t map_block, int depth) -> bool {
			if (map_block == 0 || remaining == 0) {
				return true;
			}
			std::vector<uint32_t> vals;
			if (!read_map(map_block, &vals)) {
				return false;
			}
			for (uint32_t v : vals) {
				if (remaining == 0) {
					break;
				}
				if (depth == 1) {
					out->push_back(v);
					remaining--;
				} else if (!rec(v, depth - 1)) {
					return false;
				}
			}
			return true;
		};
		if (is_signed) {
			for (int j = 0; j < 5 && remaining > 0; j++) {
				if (d.ib[j] <= 0) {
					continue;
				}
				if (!rec(static_cast<uint64_t>(d.ib[j]), j + 1)) {
					return false;
				}
			}
		}
		return remaining == 0;
	}

	bool MakeOuterFile(const Dinode& d, bool is_signed, PfsFile* out) {
		out->block_size  = outer_hdr.block_size;
		out->stored_size = static_cast<uint64_t>(d.size);
		out->inode_flags = d.flags;
		out->compressed  = (d.flags & 0x1) != 0;
		out->blocks.clear();
		if (is_signed && d.blocks > 1) {
			if (!ResolveOuterBlocks(d, is_signed, &out->blocks)) {
				if (DebugEnabled()) std::fprintf(stderr, "[pkg] ResolveOuterBlocks failed blocks=%u db0=%lld ib0=%lld ib1=%lld\n", d.blocks, (long long)d.db[0], (long long)d.ib[0], (long long)d.ib[1]);
				return false;
			}
			bool contig = true;
			for (size_t i = 1; i < out->blocks.size(); i++) {
				if (out->blocks[i] != out->blocks[i - 1] + 1) {
					contig = false;
					break;
				}
			}
			out->contiguous  = contig;
			out->start_block = contig && !out->blocks.empty() ? out->blocks.front() : 0;
		} else {
			if (d.db[0] < 0) {
				return false;
			}
			out->contiguous  = true;
			out->start_block = static_cast<uint32_t>(d.db[0]);
		}
		return true;
	}

	bool ParseOuter(uint64_t pfs_off, uint64_t pfs_size) {
		outer_pfs_off = pfs_off;
		const DinodeKind outer_kind = KindFromMode(outer_hdr.mode);
		const bool       is_signed  = (outer_hdr.mode & 0x1) != 0;
		const size_t     dsize      = DinodeSize(outer_kind);
		if (outer_hdr.block_size == 0 || outer_hdr.dinode_block_count <= 0 ||
		    outer_hdr.dinode_block_count > 1024) {
			if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: bad header bs=0x%x dbc=%lld\n", outer_hdr.block_size, (long long)outer_hdr.dinode_block_count);
			return false;
		}
		const uint64_t inode_table = static_cast<uint64_t>(outer_hdr.inode_block_start) *
		                             outer_hdr.block_size;
		const uint64_t inode_bytes = static_cast<uint64_t>(outer_hdr.dinode_block_count) *
		                             outer_hdr.block_size;
		if (inode_table + inode_bytes > pfs_size || inode_bytes > (256ULL << 20)) {
			if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: inode table out of range table=0x%llx bytes=0x%llx pfs=0x%llx\n", (unsigned long long)inode_table, (unsigned long long)inode_bytes, (unsigned long long)pfs_size);
			return false;
		}
		std::vector<uint8_t> inode_buf(static_cast<size_t>(inode_bytes));
		if (!ReadAt(pfs_off + inode_table, inode_buf.data(), inode_buf.size())) {
			if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: read inode table failed\n");
			return false;
		}
		const size_t per_block = outer_hdr.block_size / dsize;
		std::vector<Dinode> dinodes(static_cast<size_t>(outer_hdr.dinode_count));
		size_t count = 0;
		for (int64_t b = 0; b < outer_hdr.dinode_block_count && count < dinodes.size(); b++) {
			const uint8_t* base =
			    inode_buf.data() + static_cast<size_t>(b) * outer_hdr.block_size;
			for (size_t j = 0; j < per_block && count < dinodes.size(); j++) {
				dinodes[count++] = ParseDinode(base + j * dsize, outer_kind);
			}
		}
		bool found_pfs  = false;
		bool found_naps = false;
		std::unordered_set<uint32_t> visited;
		std::function<bool(uint32_t, int)> walk = [&](uint32_t inode_idx, int depth) -> bool {
			std::vector<uint8_t> block_buf;
			if (inode_idx >= dinodes.size() || depth > 64 || !visited.insert(inode_idx).second) {
				return false;
			}
			const Dinode& d = dinodes[inode_idx];
			if ((d.mode & 0x4000) == 0) {
				return true;
			}
			uint32_t nblocks;
			if (outer_kind == DinodeKind::Ppr) {
				nblocks = d.size > 0 ? static_cast<uint32_t>(
				                           (d.size + outer_hdr.block_size - 1) /
				                           outer_hdr.block_size)
				                     : 1;
				if (nblocks > 1) {
					nblocks = 1;
				}
			} else {
				nblocks = d.blocks > 0 ? d.blocks : 1;
			}
			for (uint32_t bi = 0; bi < nblocks; bi++) {
				uint64_t block_no;
				if (outer_kind == DinodeKind::Ppr) {
					block_no =
					    static_cast<uint64_t>(d.data_offset) / outer_hdr.block_size + bi;
				} else {
					block_no = static_cast<uint64_t>(d.db[0]) + bi;
				}
				block_buf.resize(outer_hdr.block_size);
				if (!ReadAt(pfs_off + block_no * outer_hdr.block_size, block_buf.data(), block_buf.size())) {
					if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: read dir block %llu failed (inode %u)\n", (unsigned long long)block_no, inode_idx);
					return false;
				}
				size_t pos = 0;
				while (pos + 16 <= block_buf.size()) {
					const uint32_t ino  = LoadLe<uint32_t>(block_buf.data() + pos);
					const int32_t  type = LoadLe<int32_t>(block_buf.data() + pos + 4);
					const int32_t  nlen = LoadLe<int32_t>(block_buf.data() + pos + 8);
					const int32_t  esz  = LoadLe<int32_t>(block_buf.data() + pos + 12);
					if (esz == 0) {
						break;
					}
					if (esz < 16 || nlen < 0 || nlen > esz - 16 ||
					    pos + static_cast<size_t>(esz) > block_buf.size()) {
						if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: bad dirent pos=%zu type=%d nlen=%d esz=%d ino=%u\n", pos, type, nlen, esz, ino);
						return false;
					}
					std::string name(reinterpret_cast<const char*>(block_buf.data() + pos + 16),
					                 static_cast<size_t>(nlen));
					const auto nul = name.find('\0');
					if (nul != std::string::npos) {
						name.resize(nul);
					}
					pos += static_cast<size_t>(esz);
					if (name.empty() || name == "." || name == ".." || ino >= dinodes.size()) {
						continue;
					}
					if (type == 3) {
						if (!walk(ino, depth + 1)) {
							return false;
						}
					} else if (type == 2) {
						if (name == "pfs_image.dat") {
							if (!MakeOuterFile(dinodes[ino], is_signed, &pfs_image_file)) {
								return false;
							}
							found_pfs = true;
						} else if (name == "naps_pkg_layout.dat") {
							if (!MakeOuterFile(dinodes[ino], is_signed, &naps_file)) {
								return false;
							}
							found_naps = true;
						}
					}
				}
			}
			return true;
		};
		if (!walk(0, 0)) {
			if (DebugEnabled()) std::fprintf(stderr, "[pkg] ParseOuter: walk failed\n");
			return false;
		}
		if (DebugEnabled()) {
			std::fprintf(stderr,
			             "[pkg] outer mode=0x%x pfs=%d naps=%d pfs_size=0x%llx naps_size=0x%llx "
			             "contig_pfs=%d\n",
			             outer_hdr.mode, found_pfs, found_naps,
			             static_cast<unsigned long long>(pfs_image_file.stored_size),
			             static_cast<unsigned long long>(naps_file.stored_size),
			             pfs_image_file.contiguous ? 1 : 0);
		}
		return found_pfs && found_naps;
	}

	// ---- NAPS ----

	uint32_t ResolveU2c(uint32_t ublock) const {
		const auto& e    = u2c[ublock >> 3];
		uint32_t    base = static_cast<uint32_t>(e[0]) | (static_cast<uint32_t>(e[1]) << 8) |
		                   (static_cast<uint32_t>(e[2]) << 16);
		if ((ublock & 7) == 0) {
			return base;
		}
		return base + e[3 + (ublock & 7) - 1];
	}

	int64_t ResolveCblockIndex(uint64_t uncompressed_offset) const {
		const uint32_t ublock = static_cast<uint32_t>(uncompressed_offset >> 18);
		if (ublock >= static_cast<uint32_t>(u2c.size()) * 8U) {
			return -1;
		}
		const uint32_t lo = ResolveU2c(ublock);
		uint32_t       hi;
		if (ublock + 1 < static_cast<uint32_t>(u2c.size()) * 8U) {
			hi = ResolveU2c(ublock + 1);
		} else {
			hi = static_cast<uint32_t>(cbi.size());
		}
		if (lo >= cbi.size()) {
			return -1;
		}
		if (hi > cbi.size()) {
			hi = static_cast<uint32_t>(cbi.size());
		}
		const uint64_t base = static_cast<uint64_t>(ublock) << 18;
		for (uint32_t i = lo; i < hi; i++) {
			const auto& c = cbi[i];
			if (!c.is_run && !c.is_terminal && uncompressed_offset == base + c.uoff_start) {
				return static_cast<int64_t>(i);
			}
		}
		return -1;
	}

	bool BuildSpans() {
		spans.clear();
		ident_files.clear();
		if (fidx.size() < 2) {
			return false;
		}
		const uint32_t num_files = static_cast<uint32_t>(fidx.size());
		total_uncompressed       = fidx.back().offset;
		for (uint32_t i = 0; i + 1 < num_files; i++) {
			const uint64_t start = fidx[i].offset;
			const uint64_t end   = fidx[i + 1].offset;
			if (end < start) {
				return false;
			}
			ident_files.push_back({start, end - start, fidx[i].type});
		}
		uint32_t expected_spans = 0;
		for (const auto& c : cbi) {
			if (!c.is_run && !c.is_terminal) {
				expected_spans++;
			}
		}
		NapsSpan* prev = nullptr;
		for (uint32_t file_index = 0; file_index < ident_files.size(); file_index++) {
			const auto& f = ident_files[file_index];
			if ((f.type & 0x40) != 0) {
				if (spans.empty()) {
					return false;
				}
				continue;
			}
			uint64_t pos = f.offset;
			uint64_t rem = f.length;
			int64_t  idx = ResolveCblockIndex(pos);
			if (idx < 0) {
				if (DebugEnabled()) {
					std::fprintf(stderr, "[pkg] NAPS: no CblockInfo at 0x%llx\n",
					             static_cast<unsigned long long>(pos));
				}
				return false;
			}
			while (rem > 0) {
				if (idx >= static_cast<int64_t>(cbi.size())) {
					return false;
				}
				const auto& c = cbi[static_cast<size_t>(idx)];
				if (c.is_run) {
					idx++;
					continue;
				}
				if (c.is_terminal) {
					return false;
				}
				const int64_t idx2 = idx + 1;
				if (idx2 >= static_cast<int64_t>(cbi.size())) {
					return false;
				}
				const auto& next = cbi[static_cast<size_t>(idx2)];
				const int64_t idx5 = next.is_run ? idx2 + 1 : idx2;
				if (idx5 >= static_cast<int64_t>(cbi.size())) {
					return false;
				}
				const auto& after = cbi[static_cast<size_t>(idx5)];
				if (after.is_run) {
					return false;
				}
				const uint32_t next_coff = next.is_run ? next.coff_end_mod : next.coff_mod;
				const int32_t  comp_len  = Delta18(next_coff, c.coff_mod);
				const int32_t  uncomp_len = Delta18(after.uoff_start, c.uoff_start);
				if (comp_len <= 0 || uncomp_len <= 0 || uncomp_len > 262144) {
					return false;
				}
				if (static_cast<uint64_t>(uncomp_len) > rem) {
					return false;
				}
				uint64_t stored_off = 0;
				if (idx > 0 && cbi[static_cast<size_t>(idx - 1)].is_run) {
					const auto& run = cbi[static_cast<size_t>(idx - 1)];
					stored_off = (static_cast<uint64_t>(run.coff_start_256k) << 18) | c.coff_mod;
				} else {
					if (prev == nullptr) {
						return false;
					}
					stored_off = prev->compressed_offset + prev->compressed_length;
				}
				NapsSpan s;
				s.index               = static_cast<uint32_t>(spans.size());
				s.file_index          = file_index;
				s.compressed_offset   = stored_off;
				s.compressed_length   = static_cast<uint32_t>(comp_len);
				s.first_chunk_comp    = c.clen_even_m1 + 1;
				s.uncompressed_offset = pos;
				s.uncompressed_length = static_cast<uint32_t>(uncomp_len);
				s.even                = c.even;
				s.odd                 = c.odd;
				s.kde                 = c.kde;
				s.shuffle             = c.shuffle;
				spans.push_back(s);
				prev = &spans.back();
				pos += static_cast<uint64_t>(uncomp_len);
				rem -= static_cast<uint64_t>(uncomp_len);
				idx++;
			}
		}
		if (spans.size() != expected_spans) {
			if (DebugEnabled()) {
				std::fprintf(stderr, "[pkg] NAPS: built %zu spans, expected %u\n", spans.size(),
				             expected_spans);
			}
			return false;
		}
		reuse_stats        = std::make_unique<FileReuse[]>(ident_files.size());
		reuse_stat_count   = ident_files.size();
		pf_recent.fill(UINT32_MAX);
		pf_recent_pos = 0;
		pf_file_last  = std::make_unique<uint32_t[]>(ident_files.size());
		for (size_t i = 0; i < ident_files.size(); i++) {
			pf_file_last[i] = UINT32_MAX;
		}
		pf_sent.fill(UINT32_MAX);
		pf_sent_pos = 0;
		if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] NAPS: %zu spans, %zu files, logical 0x%llx\n",
			             spans.size(), ident_files.size(),
			             static_cast<unsigned long long>(total_uncompressed));
		}
		// The spans hold all that a read needs: nothing looks into the tables again.
		std::vector<NapsFileOffset>().swap(fidx);
		std::vector<std::array<uint8_t, 10>>().swap(u2c);
		std::vector<NapsCblock>().swap(cbi);
		return true;
	}

	bool ParseNaps(const std::vector<uint8_t>& blob) {
		if (blob.size() < 16) {
			return false;
		}
		const uint64_t w0 = LoadLe<uint64_t>(blob.data());
		const uint64_t w1 = LoadLe<uint64_t>(blob.data() + 8);
		const uint32_t num_files   = static_cast<uint32_t>(w0 & 0xFFFFFF) + 1;
		const uint8_t  comp_type   = static_cast<uint8_t>((w0 >> 24) & 0x3);
		const uint32_t num_shuffle = static_cast<uint32_t>((w0 >> 28) & 0xF);
		const uint32_t num_ublocks = static_cast<uint32_t>((w0 >> 32) & 0x7FFFFF);
		const uint32_t num_outer   = static_cast<uint32_t>(w1 & 0xFFFFFF);
		const uint32_t num_cbi     = static_cast<uint32_t>((w1 >> 24) & 0xFFFFFF) + 2;
		if (DebugEnabled()) {
			std::fprintf(stderr,
			             "[pkg] NAPS files=%u comp=%u shuffle=%u ublocks=%u outer=%u cbi=%u\n",
			             num_files, comp_type, num_shuffle, num_ublocks, num_outer, num_cbi);
		}
		const uint64_t fidx_start = 16ULL + static_cast<uint64_t>(num_outer) * 8ULL +
		                            static_cast<uint64_t>(num_shuffle) * 8ULL;
		const uint64_t fidx_bytes = static_cast<uint64_t>(num_files) * 6ULL;
		const uint64_t u2c_count  = (static_cast<uint64_t>(num_ublocks) + 8ULL) >> 3;
		const uint64_t upos       = fidx_start + fidx_bytes;
		const uint64_t cpos       = AlignUp8(upos + u2c_count * 10ULL);
		const uint64_t total      = AlignUp8(cpos + static_cast<uint64_t>(num_cbi) * 9ULL);
		if (total > blob.size() || fidx_start + fidx_bytes > blob.size() ||
		    upos + u2c_count * 10ULL > blob.size() || num_files < 2 || num_cbi > 4000000) {
			return false;
		}
		fidx.resize(num_files);
		for (uint32_t i = 0; i < num_files; i++) {
			const uint8_t* e = blob.data() + fidx_start + static_cast<uint64_t>(i) * 6;
			uint64_t       off = 0;
			for (int k = 0; k < 5; k++) {
				off |= static_cast<uint64_t>(e[k]) << (8 * k);
			}
			fidx[i] = {off, e[5]};
		}
		u2c.resize(static_cast<size_t>(u2c_count));
		for (uint64_t i = 0; i < u2c_count; i++) {
			std::memcpy(u2c[static_cast<size_t>(i)].data(), blob.data() + upos + i * 10, 10);
		}
		cbi.resize(num_cbi);
		for (uint32_t i = 0; i < num_cbi; i++) {
			const uint8_t* raw = blob.data() + cpos + static_cast<uint64_t>(i) * 9;
			const uint64_t lo = LoadLe<uint64_t>(raw);
			const uint64_t hi = raw[8]; // bits 64..71
			auto& c = cbi[i];
			c.is_run = ((lo >> 18) & 1) != 0;
			if (!c.is_run) {
				c.coff_mod     = static_cast<uint32_t>(lo & 0x3FFFF);
				c.is_terminal  = ((lo >> 19) & 1) != 0;
				c.uoff_start   = static_cast<uint32_t>((lo >> 20) & 0x3FFFF);
				c.clen_even_m1 = static_cast<uint32_t>((lo >> 38) & 0x1FFFF);
				c.even         = static_cast<uint8_t>((lo >> 55) & 7);
				c.odd          = static_cast<uint8_t>((lo >> 58) & 7);
				c.kde = static_cast<uint8_t>(((lo >> 61) & 7) | ((hi & 7) << 3));
				c.shuffle = static_cast<uint8_t>((hi >> 4) & 15);
			} else {
				c.coff_end_mod  = static_cast<uint32_t>(lo & 0x3FFFF);
				c.tweak_idx     = static_cast<uint32_t>((lo >> 20) & 0x0FFFFFFF);
				c.key_table_idx = static_cast<uint8_t>((lo >> 48) & 3);
				c.coff_start_256k =
				    static_cast<uint32_t>(((lo >> 50) & 0x3FFF) | ((hi & 0xFF) << 14));
			}
		}
		return BuildSpans();
	}

	// The archive streamer reads long runs of consecutive spans, often across
	// several worker threads. Keep a small shared ring of recently read span
	// indices; when a span follows a recent predecessor, ask the kernel for the
	// next contiguous spans in one WILLNEED advise so their pread overlaps this
	// span's decode. A span with no recent predecessor prefetches nothing, so
	// scattered package reads do not become wasted disk traffic.
	void PrefetchNextSpanAfter(const NapsSpan& span, uint64_t read_end = 0) {
#if defined(__linux__)
		static const Common::Live::Int live_prefetch("KYTY_PKG_PREFETCH", 1);
		if (!prefetch || io.fd < 0 || live_prefetch.Get() == 0) {
			return;
		}
		bool           has_next = false;
		const uint64_t cur_end =
		    span.compressed_offset + static_cast<uint64_t>(span.compressed_length);
		if (span.index + 1 < spans.size()) {
			const auto& next = spans[static_cast<size_t>(span.index) + 1];
			has_next =
			    next.uncompressed_offset ==
			        span.uncompressed_offset + static_cast<uint64_t>(span.uncompressed_length) &&
			    next.compressed_offset == cur_end && next.compressed_length != 0;
		}
		bool sequential = false;
		if (span.file_index < reuse_stat_count && pf_file_last) {
			std::lock_guard lock(pf_mutex);
			if (StatsEnabled()) {
				// Consume an advised span as soon as it is requested. This must
				// happen before the next-contiguous check: the advised span is
				// often the last span of a run (or of a file) and has no eligible
				// successor of its own, but it was still a useful prefetch.
				for (uint32_t& at : pf_sent) {
					if (at == span.index) {
						at = UINT32_MAX;
						Stats().prefetch_used.fetch_add(1, std::memory_order_relaxed);
						break;
					}
				}
			}
			if (!has_next) {
				return;
			}
			if (pf_file_last[span.file_index] == span.index) {
				return; // same span requested again (e.g., cache hit inside it)
			}
			pf_file_last[span.file_index] = span.index;
			for (uint32_t at : pf_recent) {
				if (at != UINT32_MAX && at < spans.size() &&
				    spans[at].file_index == span.file_index &&
				    ((span.index >= 1 && at + 1 == span.index) ||
				     (span.index >= 2 && at + 2 == span.index))) {
					sequential = true;
					break;
				}
			}
			pf_recent[pf_recent_pos++ & 63] = span.index;
		}
		if (!has_next) {
			return;
		}
		if (StatsEnabled()) {
			Stats().prefetch_calls.fetch_add(1, std::memory_order_relaxed);
		}
		if (!sequential) {
			return;
		}
		if (StatsEnabled()) {
			Stats().prefetch_seq.fetch_add(1, std::memory_order_relaxed);
		}
		if (!prefetch_allowed.load(std::memory_order_relaxed)) {
			return;
		}
		if (!pfs_image_file.contiguous || outer_pfs_off == 0 ||
		    pfs_image_file.block_size == 0 ||
		    span.compressed_offset >= pfs_image_file.stored_size) {
			return;
		}
		const uint64_t pf_from = read_end == 0 ? cur_end : read_end;
		if (pf_from < span.compressed_offset || pf_from > cur_end ||
		    cur_end > pfs_image_file.stored_size) {
			return;
		}
		uint32_t last = span.index;
		uint64_t pf_end = cur_end;
		const uint32_t max_last = static_cast<uint32_t>(
		    std::min<uint64_t>(static_cast<uint64_t>(span.index) + prefetch_spans,
		                       static_cast<uint64_t>(spans.size()) - 1));
		for (uint32_t i = span.index + 1; i <= max_last; i++) {
			const auto& nxt = spans[i];
			if (nxt.uncompressed_offset !=
			        spans[i - 1].uncompressed_offset +
			            static_cast<uint64_t>(spans[i - 1].uncompressed_length) ||
			    nxt.compressed_offset != pf_end || nxt.compressed_length == 0) {
				break;
			}
			pf_end = nxt.compressed_offset + static_cast<uint64_t>(nxt.compressed_length);
			last = i;
		}
		if (last == span.index || pf_end > pfs_image_file.stored_size || pf_end <= cur_end) {
			return;
		}
		const uint64_t base = outer_pfs_off +
		                      static_cast<uint64_t>(pfs_image_file.start_block) *
		                          pfs_image_file.block_size;
		const uint64_t pf_start = base + pf_from;
		const uint64_t pf_len   = pf_end - pf_from;
		if (StatsEnabled()) {
			Stats().prefetch_issued.fetch_add(1, std::memory_order_relaxed);
			Stats().prefetch_bytes.fetch_add(pf_len, std::memory_order_relaxed);
			std::lock_guard lock(pf_mutex);
			for (uint32_t i = span.index + 1; i <= last; i++) {
				pf_sent[pf_sent_pos++ & 511] = i;
			}
		}
		::posix_fadvise(io.fd, static_cast<off_t>(pf_start), static_cast<off_t>(pf_len),
		                POSIX_FADV_WILLNEED);
#else
		(void)span;
#endif
	}

	uint32_t PartialStop(uint32_t need, uint32_t limit, size_t step = 0) const {
		const size_t use_step = step == 0 ? partial_step : step;
		if (partial_step == 0 || use_step == 0 || need >= limit) {
			return limit;
		}
		const uint64_t rounded = (static_cast<uint64_t>(need) + use_step - 1) &
		                         ~(static_cast<uint64_t>(use_step) - 1);
		return static_cast<uint32_t>(std::min<uint64_t>(limit, rounded));
	}

	bool DecodeSpanInto(const NapsSpan& span, const uint8_t* stored, uint8_t* out,
	                    uint32_t stop = 0) {
		const uint32_t valid = stop == 0 || stop > span.uncompressed_length
		                           ? span.uncompressed_length
		                           : stop;
		if (span.kde != 0 || span.shuffle != 0) {
			if (DebugEnabled()) {
				std::fprintf(stderr, "[pkg] span %u unsupported kde=%u shuffle=%u\n", span.index,
				             span.kde, span.shuffle);
			}
			return false;
		}
		if (span.compressed_length == span.uncompressed_length) {
			std::memcpy(out, stored, valid);
			return true;
		}
		const bool zero_candidate =
		    ((span.odd == 1 && span.compressed_length == 16 && span.uncompressed_length > 16) ||
		     (span.odd == 0 && span.compressed_length == 8 && span.uncompressed_length > 8 &&
		      span.uncompressed_length <= 131072)) &&
		    span.first_chunk_comp == 8 && span.even == 1 && span.kde == 0 && span.shuffle == 0;
		if (zero_candidate) {
			bool ok = true;
			for (uint32_t i = 0; i + 8 <= span.compressed_length; i += 8) {
				if (stored[i + 6] != 0x40 || stored[i + 7] != 0) {
					ok = false;
					break;
				}
			}
			if (ok) {
				std::memset(out, 0, valid);
				return true;
			}
		}
		const int flags = ((span.even & 4) != 0 ? 0x02 : 0) |
		                  ((span.even & 2) != 0 ? 0x01 : 0) |
		                  ((span.odd & 4) != 0 ? 0x20 : 0) |
		                  ((span.odd & 2) != 0 ? 0x10 : 0);
		const size_t first_chunk =
		    span.uncompressed_length > 131072 ? span.first_chunk_comp : 0;
		const int rc = kyty_kraken_decode_pfs_block(stored, span.compressed_length,
		                                            span.uncompressed_length, flags, first_chunk,
		                                            out, span.uncompressed_length, valid);
		if (rc != 0) {
			if (DebugEnabled()) {
				std::fprintf(stderr,
				             "[pkg] Kraken span %u failed rc=%d comp=%u uncomp=%u first=%u even=%u odd=%u\n",
				             span.index, rc, span.compressed_length, span.uncompressed_length,
				             span.first_chunk_comp, span.even, span.odd);
			}
			return false;
		}
		return true;
	}

	bool DecodeSpan(const NapsSpan& span, const uint8_t* stored, SpanBuffer* out) {
		if (!out->Resize(span.uncompressed_length)) {
			return false;
		}
		return DecodeSpanInto(span, stored, out->data());
	}

	// Decode only the first 128 KiB chunk of a larger span. The chunk is compressed and decoded
	// on its own; chunk 1 needs chunk 0 as history, but a request that stays in chunk 0 never
	// needs chunk 1.
	bool DecodeSpanPrefixInto(const NapsSpan& span, const uint8_t* stored, uint32_t stored_len,
	                          uint8_t* out, uint32_t stop = 0) {
		constexpr uint32_t kChunkMax = 0x20000;
		if (span.uncompressed_length <= kChunkMax || stored_len == 0 ||
		    stored_len != span.first_chunk_comp) {
			return false;
		}
		if (span.kde != 0 || span.shuffle != 0) {
			if (DebugEnabled()) {
				std::fprintf(stderr, "[pkg] span %u unsupported kde=%u shuffle=%u\n", span.index,
				             span.kde, span.shuffle);
			}
			return false;
		}
		const uint32_t valid = stop == 0 || stop > kChunkMax ? kChunkMax : stop;
		if (stored_len == kChunkMax) {
			std::memcpy(out, stored, valid);
			return true;
		}
		const bool zero_candidate =
		    span.odd == 1 && span.compressed_length == 16 && span.uncompressed_length > 16 &&
		    span.first_chunk_comp == 8 && span.even == 1 && span.kde == 0 && span.shuffle == 0;
		if (zero_candidate && stored_len == 8) {
			if (stored[6] == 0x40 && stored[7] == 0) {
				std::memset(out, 0, valid);
				return true;
			}
		}
		const int flags = ((span.even & 4) != 0 ? 0x02 : 0) |
		                  ((span.even & 2) != 0 ? 0x01 : 0);
		const int rc = kyty_kraken_decode_pfs_block(stored, stored_len, kChunkMax, flags, 0, out,
		                                            kChunkMax, valid);
		if (rc != 0) {
			if (DebugEnabled()) {
				std::fprintf(stderr,
				             "[pkg] Kraken prefix span %u failed rc=%d comp=%u first=%u even=%u\n",
				             span.index, rc, stored_len, span.first_chunk_comp, span.even);
			}
			return false;
		}
		return true;
	}

	static size_t CacheEntryUnits(const SpanBuffer& data) {
		return std::max<size_t>(1, (data.length() + 0x1FFFFULL) / 0x20000ULL);
	}

	void RebalanceHotLocked() {
		if (!cache_2q) {
			return;
		}
		const size_t hot_limit = std::max<size_t>(1, cache_effective * 4 / 5);
		while (cache_hot_units > hot_limit && cache_hot.size() > 1) {
			auto& back = cache_hot.back();
			cache_hot.splice(cache_cold.begin(), cache_hot, std::prev(cache_hot.end()));
			cache_map[back.index].hot = false;
			cache_hot_units -= back.units;
		}
	}

	void TouchCacheHitLocked(CacheRef& ref) {
		if (!cache_2q) {
			cache_cold.splice(cache_cold.begin(), cache_cold, ref.it);
			return;
		}
		if (ref.hot) {
			cache_hot.splice(cache_hot.begin(), cache_hot, ref.it);
		} else {
			const size_t units = ref.it->units;
			cache_cold.splice(cache_hot.begin(), cache_cold, ref.it);
			ref.hot = true;
			cache_hot_units += units;
			RebalanceHotLocked();
		}
	}

	void InsertCacheEntryLocked(uint32_t index,
	                            const std::shared_ptr<const SpanBuffer>& data,
	                            std::vector<std::shared_ptr<const SpanBuffer>>* retired) {
		if (!data) {
			return;
		}
		const size_t units = CacheEntryUnits(*data);
		auto         it    = cache_map.find(index);
		if (it != cache_map.end()) {
			auto& ref = it->second;
			const size_t old_units = ref.it->units;
			cache_units -= old_units;
			if (cache_2q && ref.hot) {
				cache_hot_units -= old_units;
			}
			if (retired != nullptr) {
				retired->push_back(std::move(ref.it->data));
			}
			ref.it->data  = data;
			ref.it->units = units;
			if (cache_2q) {
				if (!ref.hot) {
					cache_cold.splice(cache_hot.begin(), cache_cold, ref.it);
					ref.hot = true;
				} else {
					cache_hot.splice(cache_hot.begin(), cache_hot, ref.it);
				}
				cache_hot_units += units;
				RebalanceHotLocked();
			} else {
				cache_cold.splice(cache_cold.begin(), cache_cold, ref.it);
			}
		} else {
			cache_cold.push_front(CacheEntry {index, units, data});
			cache_map[index] = CacheRef {cache_cold.begin(), false};
		}
		cache_units += units;
		// KYTY_PKG_CACHE_MB can change while a game runs (common/liveFlags.h).
		static const Common::Live::Int live_mb("KYTY_PKG_CACHE_MB", 0);
		const int    mb     = live_mb.Get();
		const size_t wanted = mb >= 16 && mb <= 4096 ? static_cast<size_t>(mb) * 8 : ParseCacheCapacity();
		if (wanted != cache_capacity) {
			cache_capacity = cache_effective = wanted;
			last_pressure_ms                 = 0; // low memory shrinks it again at once
		}
		if (cache_adaptive) {
			const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
			                        std::chrono::steady_clock::now().time_since_epoch())
			                        .count();
			if (now_ms - last_pressure_ms >= 1000) {
				last_pressure_ms = now_ms;
				const uint64_t avail_kb = ReadMemAvailableKb();
				const double   psi      = ReadMemoryPressureSomeAvg10();
				// Prefetching uses page cache ahead of demand; when memory is tight its
				// allocation/reclaim churn is counterproductive, while the decoded span cache
				// is still worth keeping. Gate only the readahead on pressure.
				const bool pf_ok = avail_kb == 0 ||
				                   (avail_kb >= 1024ULL * 1024 &&
				                    (prefetch_psi < 0.0 || psi < prefetch_psi));
				prefetch_allowed.store(prefetch && pf_ok, std::memory_order_relaxed);
				const size_t   min_units = std::max<size_t>(128, cache_capacity / 16);
				const size_t   half      = std::max(min_units, cache_capacity / 2);
				const size_t   quarter   = std::max(min_units, cache_capacity / 4);
				const size_t   eighth    = std::max(min_units, cache_capacity / 8);
				size_t         target    = cache_capacity;
				// Only shrink when MemAvailable is genuinely low. PSI alone was tried and
				// rejected: PSI kept rising even with the cache at 32 MiB (the freed pages
				// were immediately refilled by the package's page cache), while the cache hit
				// rate fell from ~30% at 256 MiB to ~7% at 32-64 MiB.
				if (avail_kb != 0 && avail_kb < 256ULL * 1024) {
					target = eighth;
				} else if (avail_kb != 0 && avail_kb < 512ULL * 1024) {
					target = quarter;
				} else if (avail_kb != 0 && avail_kb < 1024ULL * 1024) {
					target = half;
				}
				if (target < cache_effective) {
					cache_effective       = target;
					low_pressure_since_ms = 0;
					SpanBufferPool::Instance().Trim();
				} else if (target > cache_effective) {
					// Grow back by doubling after a minute of low pressure, but only with room
					// for the new bytes above the 1 GiB shrink threshold (no oscillation).
					// PSI alone was rejected as a gate: the title's baseline memory PSI is a
					// few percent even when plenty of memory is free, which kept a shrunk cache
					// from ever growing back.
					const size_t   desired =
					    std::min(cache_capacity, cache_effective * 2);
					const uint64_t grow_kb =
					    static_cast<uint64_t>(desired - cache_effective) * 0x20000ULL / 1024ULL;
					if (psi < 10.0 &&
					    (avail_kb == 0 || avail_kb > 1024ULL * 1024 + grow_kb)) {
						if (low_pressure_since_ms == 0) {
							low_pressure_since_ms = now_ms;
						} else if (now_ms - low_pressure_since_ms >= 60000) {
							cache_effective = desired;
							low_pressure_since_ms = 0;
						}
					} else {
						low_pressure_since_ms = 0;
					}
				} else {
					low_pressure_since_ms = 0;
				}
				if (StatsEnabled()) {
					Stats().cache_effective_units.store(cache_effective,
					                                    std::memory_order_relaxed);
					Stats().memory_psi_x100.store(
					    static_cast<uint64_t>(std::max(0.0, psi) * 100.0 + 0.5),
					    std::memory_order_relaxed);
					Stats().mem_available_mb.store(avail_kb / 1024,
					                               std::memory_order_relaxed);
					Stats().prefetch_on.store(prefetch_allowed.load(std::memory_order_relaxed) ? 1 : 0,
					                          std::memory_order_relaxed);
				}
			}
		}
		RebalanceHotLocked();
		while (cache_units > cache_effective && cache_cold.size() + cache_hot.size() > 1) {
			if (!cache_cold.empty()) {
				auto& back = cache_cold.back();
				cache_units -= back.units;
				cache_map.erase(back.index);
				if (retired != nullptr) {
					retired->push_back(std::move(back.data));
				}
				cache_cold.pop_back();
			} else {
				auto& back = cache_hot.back();
				cache_units -= back.units;
				cache_hot_units -= back.units;
				cache_map.erase(back.index);
				if (retired != nullptr) {
					retired->push_back(std::move(back.data));
				}
				cache_hot.pop_back();
			}
		}
	}

	enum class SpanSlot { Hit, Mine, Busy };

	struct SpanReservation {
		SpanSlot                                    slot = SpanSlot::Busy;
		std::shared_ptr<const SpanBuffer> hit;
		// Existing cached data shorter than the request: not a hit, but a full chunk 0
		// can serve as history for decoding only chunk 1.
		std::shared_ptr<const SpanBuffer> stale;
		std::shared_ptr<Inflight>                   inflight;
	};

	SpanReservation TryReserveSpan(uint32_t index, uint32_t need_end) {
		const bool      stats = TimingEnabled();
		SpanReservation result;
		const auto      lock_t0 = stats ? std::chrono::steady_clock::now()
		                                : std::chrono::steady_clock::time_point {};
		std::lock_guard lock(cache_mutex);
		if (stats) {
			NoteCallLock(static_cast<uint64_t>(
			    std::chrono::duration_cast<std::chrono::nanoseconds>(
			        std::chrono::steady_clock::now() - lock_t0)
			        .count()));
		}
		auto            it = cache_map.find(index);
		if (it != cache_map.end() && it->second.it->data &&
		    it->second.it->data->length() >= need_end) {
			TouchCacheHitLocked(it->second);
			result.slot = SpanSlot::Hit;
			result.hit  = it->second.it->data;
			if (stats) {
				Stats().cache_hits.fetch_add(1, std::memory_order_relaxed);
				NoteCallCacheHit();
			}
			return result;
		}
		if (it != cache_map.end() && it->second.it->data) {
			result.stale = it->second.it->data;
		}
		if (stats) {
			Stats().cache_misses.fetch_add(1, std::memory_order_relaxed);
			NoteCallCacheMiss();
		}
		auto iit = inflight.find(index);
		if (iit != inflight.end()) {
			result.slot = SpanSlot::Busy;
			return result;
		}
		result.slot     = SpanSlot::Mine;
		result.inflight = std::make_shared<Inflight>();
		inflight.emplace(index, result.inflight);
		return result;
	}

	void PublishReservedSpan(uint32_t index, const std::shared_ptr<Inflight>& inf,
	                         const std::shared_ptr<const SpanBuffer>& result) {
		std::vector<std::shared_ptr<const SpanBuffer>> retired;
		{
			const bool lock_stats = TimingEnabled();
			const auto lock_t0 = lock_stats ? std::chrono::steady_clock::now()
			                                : std::chrono::steady_clock::time_point {};
			std::lock_guard lock(cache_mutex);
			if (lock_stats) {
				NoteCallLock(static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - lock_t0)
				        .count()));
			}
			if (result) {
				InsertCacheEntryLocked(index, result, &retired);
			}
			auto it = inflight.find(index);
			if (it != inflight.end() && it->second == inf) {
				inflight.erase(it);
			}
		}
		retired.clear();
		inf->promise.set_value(result);
	}

	struct PendingSpan {
		Impl*                     owner    = nullptr;
		uint32_t                  index    = 0;
		std::shared_ptr<Inflight> inflight;
		bool                      active = false;

		~PendingSpan() {
			if (active) {
				owner->PublishReservedSpan(index, inflight, {});
			}
		}

		void Resolve(const std::shared_ptr<const SpanBuffer>& data) {
			if (!active) {
				return;
			}
			active = false;
			owner->PublishReservedSpan(index, inflight, data);
		}
	};

	std::shared_ptr<const SpanBuffer> GetSpan(const NapsSpan& span, uint32_t need_end) {
		constexpr uint32_t kChunkMax = 0x20000;
		if (need_end == 0) {
			need_end = 1;
		}
		if (need_end > span.uncompressed_length) {
			need_end = span.uncompressed_length;
		}
		const bool stats = TimingEnabled();
		const bool prefix_ok = prefix_decode && span.uncompressed_length > kChunkMax &&
		                       need_end <= kChunkMax && span.first_chunk_comp > 0 &&
		                       span.first_chunk_comp <= span.compressed_length;
		for (;;) {
			std::shared_ptr<Inflight>                   inf;
			std::shared_ptr<const SpanBuffer> prefix;
			bool                                        leader = false;
			{
				const auto lock_t0 = stats ? std::chrono::steady_clock::now()
				                           : std::chrono::steady_clock::time_point {};
				std::lock_guard lock(cache_mutex);
				if (stats) {
					NoteCallLock(static_cast<uint64_t>(
					    std::chrono::duration_cast<std::chrono::nanoseconds>(
					        std::chrono::steady_clock::now() - lock_t0)
					        .count()));
				}
				auto            it = cache_map.find(span.index);
				if (span.file_index < reuse_stat_count) {
					auto& fr = reuse_stats[span.file_index];
					const bool seen = it != cache_map.end() && it->second.it->data;
					(seen ? fr.hits : fr.misses).fetch_add(1, std::memory_order_relaxed);
					// Evaluate the file's underlying span reuse (ignoring shortened
					// prefix entries) in windows of 512 accesses. Low-reuse files use
					// partial chunk-0 output; high-reuse files keep chunk 0 whole.
					if (fr.hits.load(std::memory_order_relaxed) +
					        fr.misses.load(std::memory_order_relaxed) >= 512) {
						const uint32_t h = fr.hits.exchange(0, std::memory_order_relaxed);
						const uint32_t m = fr.misses.exchange(0, std::memory_order_relaxed);
						if (h + m >= 256) {
							const uint32_t rate = h * 100u / (h + m);
							if (rate <= 15) {
								fr.partial.store(1, std::memory_order_relaxed);
							} else if (rate >= 25) {
								fr.partial.store(0, std::memory_order_relaxed);
							}
						}
					}
				}
				if (it != cache_map.end() && it->second.it->data &&
				    it->second.it->data->length() >= need_end) {
					TouchCacheHitLocked(it->second);
					auto data = it->second.it->data;
					if (stats) {
						Stats().cache_hits.fetch_add(1, std::memory_order_relaxed);
						NoteCallCacheHit();
					}
					return data;
				}
				if (prefix_decode && need_end > kChunkMax &&
				    span.uncompressed_length > kChunkMax && it != cache_map.end() &&
				    it->second.it->data && it->second.it->data->length() >= kChunkMax) {
					// A cached full chunk 0 (or a partial span whose chunk 0 is
					// complete) is enough history to decode only chunk 1 again.
					prefix = it->second.it->data;
				}
				if (stats) {
					Stats().cache_misses.fetch_add(1, std::memory_order_relaxed);
					NoteCallCacheMiss();
				}
				auto iit = inflight.find(span.index);
				if (iit != inflight.end()) {
					inf = iit->second;
				} else {
					inf = std::make_shared<Inflight>();
					inflight.emplace(span.index, inf);
					leader = true;
				}
			}

			if (!leader) {
				const auto t0   = std::chrono::steady_clock::now();
				auto       data = inf->future.get();
				if (stats) {
					const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
					                    std::chrono::steady_clock::now() - t0)
					                    .count();
					Stats().wait_ns.fetch_add(static_cast<uint64_t>(ns),
					                          std::memory_order_relaxed);
					NoteCallWait(static_cast<uint64_t>(ns));
					Stats().wait_calls.fetch_add(1, std::memory_order_relaxed);
				}
				if (!data) {
					return {};
				}
				if (data->length() >= need_end) {
					return data;
				}
				// The leader decoded only the first chunk; retry for the full span.
				continue;
			}

			auto     data          = std::make_shared<SpanBuffer>();
			bool     ok            = false;
			uint64_t decoded_added = 0;
			{
				const auto t0          = std::chrono::steady_clock::now();
				const auto cpu_t0      = stats ? ThreadCpuNowNs() : 0;
				bool       path_prefix = false;
				bool       path_chunk1 = false;
				bool       path_full   = false;
				thread_local std::vector<uint8_t> stored;
				ThreadBufferTrim stored_trim {stored, kThreadStoredKeep};
				const bool low_reuse = partial_chunk0 == 2 &&
				    span.file_index < reuse_stat_count &&
				    reuse_stats[span.file_index].partial.load(std::memory_order_relaxed) != 0;
				const size_t auto_partial_step =
				    low_reuse ? std::min<size_t>(partial_step, 8 * 1024) : partial_step;
				if (prefix && span.first_chunk_comp > 0 &&
				    span.first_chunk_comp < span.compressed_length) {
					const uint32_t c1_len = span.compressed_length - span.first_chunk_comp;
					stored.resize(c1_len);
					if (ReadOuterFile(pfs_image_file,
					                  span.compressed_offset + span.first_chunk_comp,
					                  stored.data(), stored.size())) {
						PrefetchNextSpanAfter(span);
						if (data->Resize(span.uncompressed_length)) {
							std::memcpy(data->data(), prefix->data(), kChunkMax);
							const int flags = ((span.even & 4) != 0 ? 0x02 : 0) |
							                  ((span.even & 2) != 0 ? 0x01 : 0) |
							                  ((span.odd & 4) != 0 ? 0x20 : 0) |
							                  ((span.odd & 2) != 0 ? 0x10 : 0);
							const uint32_t stop = PartialStop(
							    need_end, span.uncompressed_length, low_reuse ? auto_partial_step : 0);
							const int rc = kyty_kraken_decode_pfs_chunk1(
							    stored.data(), stored.size(), span.uncompressed_length, flags,
							    data->data(), data->length(), stop);
							if (rc == 0) {
								ok = true;
								data->SetLength(stop);
								decoded_added = stop - kChunkMax;
								Stats().dec_reuse.fetch_add(1, std::memory_order_relaxed);
								if (stop < span.uncompressed_length) {
									Stats().dec_partial.fetch_add(1, std::memory_order_relaxed);
									Stats().dec_partial_saved.fetch_add(
									    span.uncompressed_length - stop, std::memory_order_relaxed);
								}
								path_chunk1   = true;
							} else if (DebugEnabled()) {
								std::fprintf(
								    stderr,
								    "[pkg] Kraken chunk1 span %u failed rc=%d comp=%u first=%u\n",
								    span.index, rc, span.compressed_length, span.first_chunk_comp);
							}
						}
					}
				}
				if (!ok && prefix_ok && !prefix) {
					stored.resize(span.first_chunk_comp);
					if (ReadOuterFile(pfs_image_file, span.compressed_offset, stored.data(),
					                  stored.size())) {
						PrefetchNextSpanAfter(span, span.compressed_offset + span.first_chunk_comp);
						if (data->Resize(kChunkMax)) {
							// Chunk 0 is normally cached whole: a shortened chunk-0 prefix
							// makes a later request in the same span re-decode it from
							// scratch (phase 1 can't resume), which can cancel the
							// phase-2 saving. KYTY_PKG_PARTIAL_CHUNK0=1 experiments with
							// partial chunk-0 output for low-reuse files.
							const bool auto_partial = low_reuse;
							const bool use_partial = partial_chunk0 == 1 || auto_partial;
							const size_t chunk0_step = auto_partial ? auto_partial_step : partial_step;
							const uint32_t stop = use_partial ? PartialStop(need_end, kChunkMax, chunk0_step)
							                                  : kChunkMax;
							ok = DecodeSpanPrefixInto(span, stored.data(),
							                          static_cast<uint32_t>(stored.size()),
							                          data->data(), stop);
							if (ok) {
								if (stop < kChunkMax) {
									data->SetLength(stop);
									Stats().dec_partial.fetch_add(1, std::memory_order_relaxed);
									if (auto_partial) {
										Stats().dec_partial0.fetch_add(1, std::memory_order_relaxed);
									}
									Stats().dec_partial_saved.fetch_add(
									    kChunkMax - stop, std::memory_order_relaxed);
								}
								decoded_added = data->length();
								path_prefix   = true;
							}
						}
					}
				}
				if (!ok) {
					data->Clear();
					stored.resize(span.compressed_length);
					if (ReadOuterFile(pfs_image_file, span.compressed_offset, stored.data(),
					                  stored.size())) {
						PrefetchNextSpanAfter(span);
						// If chunk 0 alone can cover the request, stop within it;
						// otherwise still decode all of chunk 0 as chunk 1 history
						// and stop at the requested point in chunk 1.
						uint32_t stop = 0;
						if (prefix_decode && partial_step != 0 && need_end > kChunkMax &&
						    span.uncompressed_length > kChunkMax) {
							stop = PartialStop(need_end, span.uncompressed_length,
							                   low_reuse ? auto_partial_step : 0);
						}
						if (data->Resize(span.uncompressed_length)) {
							ok = DecodeSpanInto(span, stored.data(), data->data(), stop);
						}
						if (ok) {
							if (stop != 0 && stop < span.uncompressed_length) {
								data->SetLength(stop);
								Stats().dec_partial.fetch_add(1, std::memory_order_relaxed);
								Stats().dec_partial_saved.fetch_add(
								    span.uncompressed_length - stop, std::memory_order_relaxed);
							}
							decoded_added = data->length();
							path_full     = true;
						}
					}
				}
				if (stats) {
					const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
					                    std::chrono::steady_clock::now() - t0)
					                    .count();
					const uint64_t cpu_ns = ThreadCpuNowNs() - cpu_t0;
					Stats().decode_ns.fetch_add(static_cast<uint64_t>(ns),
					                            std::memory_order_relaxed);
					Stats().cpu_ns.fetch_add(cpu_ns, std::memory_order_relaxed);
					NoteCallDecode(static_cast<uint64_t>(ns), cpu_ns);
					NoteCallSpans(1);
					Stats().spans_decoded.fetch_add(1, std::memory_order_relaxed);
					if (ok) {
						Stats().decoded_bytes.fetch_add(decoded_added,
						                                 std::memory_order_relaxed);
						Stats().dec_need_bytes.fetch_add(need_end, std::memory_order_relaxed);
						if (path_prefix) {
							Stats().dec_prefix.fetch_add(1, std::memory_order_relaxed);
						} else if (path_chunk1) {
							Stats().dec_chunk1.fetch_add(1, std::memory_order_relaxed);
						} else if (path_full) {
							Stats().dec_full.fetch_add(1, std::memory_order_relaxed);
						}
					}
				}
			}
			std::shared_ptr<const SpanBuffer> result;
			std::vector<std::shared_ptr<const SpanBuffer>> retired;
			if (ok) {
				result = data;
				const auto lock_t0 = stats ? std::chrono::steady_clock::now()
				                           : std::chrono::steady_clock::time_point {};
				std::lock_guard lock(cache_mutex);
				if (stats) {
					NoteCallLock(static_cast<uint64_t>(
					    std::chrono::duration_cast<std::chrono::nanoseconds>(
					        std::chrono::steady_clock::now() - lock_t0)
					        .count()));
				}
				InsertCacheEntryLocked(span.index, result, &retired);
			}
			// Drop the reservation before waking waiters: one that needs the full span after a
			// prefix must find either the upgraded cache entry or no inflight, not this resolved one.
			{
				const auto lock_t0 = stats ? std::chrono::steady_clock::now()
				                           : std::chrono::steady_clock::time_point {};
				std::lock_guard lock(cache_mutex);
				if (stats) {
					NoteCallLock(static_cast<uint64_t>(
					    std::chrono::duration_cast<std::chrono::nanoseconds>(
					        std::chrono::steady_clock::now() - lock_t0)
					        .count()));
				}
				auto            it = inflight.find(span.index);
				if (it != inflight.end() && it->second == inf) {
					inflight.erase(it);
				}
			}
			retired.clear();
			inf->promise.set_value(result);
			return result;
		}
	}

	bool FindSpanIndex(uint64_t offset, size_t* out) const {
		size_t lo = 0, hi = spans.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			const auto&  s   = spans[mid];
			if (s.uncompressed_offset + s.uncompressed_length > offset) {
				hi = mid;
			} else {
				lo = mid + 1;
			}
		}
		if (lo >= spans.size() || offset < spans[lo].uncompressed_offset) {
			return false;
		}
		*out = lo;
		return true;
	}

	bool SpansContiguous(uint32_t first, uint32_t last) const {
		for (uint32_t i = first + 1; i <= last; i++) {
			const auto& a = spans[i - 1];
			const auto& b = spans[i];
			if (b.uncompressed_offset != a.uncompressed_offset + a.uncompressed_length ||
			    b.compressed_offset != a.compressed_offset + a.compressed_length) {
				return false;
			}
		}
		return true;
	}

	// One pread for a request that crosses spans, cut end spans included. A cut span at the start or end goes
	// through the cache (the next request often starts where this one ended); whole spans between them decode
	// straight into the caller's buffer. Returns the bytes written from the start of the request; 0: fall back.
	uint64_t ReadSpan(uint64_t offset, uint32_t size, uint8_t* output) {
		if (spans.empty() || size == 0) {
			return 0;
		}
		const uint64_t end_offset = offset + size;
		size_t         first_found = 0;
		size_t         last_found  = 0;
		if (!FindSpanIndex(offset, &first_found) ||
		    !FindSpanIndex(end_offset - 1, &last_found)) {
			return 0;
		}
		if (first_found == last_found) {
			return 0;
		}
		uint32_t       first         = static_cast<uint32_t>(first_found);
		const uint32_t original_last = static_cast<uint32_t>(last_found);
		// Check before reserving anything: a span that is not back to back makes the caller fall
		// back span by span straight away, with no reserved entry left behind for waiters.
		const uint32_t precheck_last = static_cast<uint32_t>(
		    std::min<uint64_t>(original_last, static_cast<uint64_t>(first) + kMaxSpanRun));
		if (!SpansContiguous(first, precheck_last)) {
			return 0;
		}
		uint64_t       produced = 0;

		PendingSpan head_pending;
		std::shared_ptr<const SpanBuffer> head_prefix;
		const uint32_t head_cut =
		    static_cast<uint32_t>(offset - spans[first].uncompressed_offset);
		if (head_cut != 0) {
			const uint32_t avail = spans[first].uncompressed_length - head_cut;
			const uint32_t take  = std::min<uint32_t>(avail, size);
			auto reservation     = TryReserveSpan(first, head_cut + take);
			if (reservation.slot == SpanSlot::Busy) {
				return 0;
			}
			if (reservation.slot == SpanSlot::Hit) {
				std::memcpy(output, reservation.hit->data() + head_cut, take);
				produced = take;
				first++;
				if (take < avail) {
					return produced;
				}
			} else {
				head_pending.owner    = this;
				head_pending.index    = first;
				head_pending.inflight = reservation.inflight;
				head_pending.active   = true;
				head_prefix           = std::move(reservation.stale);
			}
		}
		uint32_t last = static_cast<uint32_t>(
		    std::min<uint64_t>(static_cast<uint64_t>(original_last) + 1,
		                       static_cast<uint64_t>(first) + kMaxSpanRun) -
		    1);

		const bool     reaches_end = last == original_last;
		uint32_t       tail_take   = 0;
		bool           tail_cut    = false;
		if (reaches_end) {
			const auto& tail_span = spans[last];
			tail_take = static_cast<uint32_t>(end_offset - tail_span.uncompressed_offset);
			tail_cut  = tail_take < tail_span.uncompressed_length;
		}

		PendingSpan    tail_pending;
		std::shared_ptr<const SpanBuffer> tail_prefix;
		int64_t        read_first = static_cast<int64_t>(first);
		int64_t        read_last  = static_cast<int64_t>(last);
		if (tail_cut) {
			auto reservation = TryReserveSpan(last, tail_take);
			if (reservation.slot == SpanSlot::Hit ||
			    reservation.slot == SpanSlot::Busy) {
				read_last--;
			} else {
				tail_pending.owner    = this;
				tail_pending.index    = last;
				tail_pending.inflight = reservation.inflight;
				tail_pending.active   = true;
				tail_prefix           = std::move(reservation.stale);
			}
		}
		if (read_last < read_first) {
			return produced;
		}
		const uint32_t read_first_u = static_cast<uint32_t>(read_first);
		const uint32_t read_last_u  = static_cast<uint32_t>(read_last);
		if (!SpansContiguous(read_first_u, read_last_u)) {
			return produced;
		}

		constexpr uint32_t kChunkMax = 0x20000;
		bool               tail_prefix_only = false;
		if (tail_pending.active && prefix_decode && tail_pending.index == read_last_u) {
			const auto& tail_span = spans[tail_pending.index];
			tail_prefix_only = tail_span.uncompressed_length > kChunkMax &&
			                   tail_take <= kChunkMax && tail_span.first_chunk_comp > 0 &&
			                   tail_span.first_chunk_comp <= tail_span.compressed_length;
		}
		const uint64_t compressed_offset = spans[read_first_u].compressed_offset;
		uint64_t       compressed_size =
		    spans[read_last_u].compressed_offset + spans[read_last_u].compressed_length -
		    compressed_offset;
		if (tail_prefix_only) {
			compressed_size = spans[read_last_u].compressed_offset +
			                  spans[read_last_u].first_chunk_comp - compressed_offset;
		}
		thread_local std::vector<uint8_t> input;
		ThreadBufferTrim input_trim {input, kThreadInputKeep};
		if (input.size() < compressed_size) {
			input.resize(static_cast<size_t>(compressed_size));
		}
		const bool stats  = TimingEnabled();
		const auto t0     = stats ? std::chrono::steady_clock::now()
		                          : std::chrono::steady_clock::time_point {};
		const auto cpu_t0 = stats ? ThreadCpuNowNs() : 0;
		bool       ok    = ReadOuterFile(pfs_image_file, compressed_offset, input.data(),
		                                 static_cast<size_t>(compressed_size));
		if (ok) {
			PrefetchNextSpanAfter(spans[read_last_u], compressed_offset + compressed_size);
		}
		uint32_t   attempted     = 0;
		uint64_t   decoded_bytes = 0;
		if (ok) {
			const uint8_t* base = input.data();
			for (uint32_t i = read_first_u; ok && i <= read_last_u; i++) {
				const auto&    span       = spans[i];
				const uint8_t* in         = base + (span.compressed_offset - compressed_offset);
				const uint64_t span_begin = std::max<uint64_t>(offset, span.uncompressed_offset);
				const uint64_t span_end   = std::min<uint64_t>(
				    end_offset, span.uncompressed_offset + span.uncompressed_length);
				if (span_begin >= span_end) {
					ok = false;
					break;
				}
				const uint32_t slice_off = static_cast<uint32_t>(span_begin - span.uncompressed_offset);
				const uint32_t slice_len = static_cast<uint32_t>(span_end - span_begin);
				attempted++;
				if (head_pending.active && i == head_pending.index) {
					constexpr uint32_t kChunkMax = 0x20000;
					auto     data   = std::make_shared<SpanBuffer>();
					bool     head_ok = false;
					uint64_t added   = span.uncompressed_length;
					if (head_prefix && head_prefix->length() >= kChunkMax &&
					    head_prefix->length() < span.uncompressed_length &&
					    span.uncompressed_length > kChunkMax && span.kde == 0 &&
					    span.shuffle == 0 && span.first_chunk_comp > 0 &&
					    span.first_chunk_comp < span.compressed_length &&
					    data->Resize(span.uncompressed_length)) {
						std::memcpy(data->data(), head_prefix->data(), kChunkMax);
						const int flags = ((span.even & 4) != 0 ? 0x02 : 0) |
						                  ((span.even & 2) != 0 ? 0x01 : 0) |
						                  ((span.odd & 4) != 0 ? 0x20 : 0) |
						                  ((span.odd & 2) != 0 ? 0x10 : 0);
						const int rc = kyty_kraken_decode_pfs_chunk1(
						    in + span.first_chunk_comp,
						    span.compressed_length - span.first_chunk_comp,
						    span.uncompressed_length, flags, data->data(),
						    data->length(), span.uncompressed_length);
						if (rc == 0) {
							head_ok = true;
							added   = span.uncompressed_length - kChunkMax;
							Stats().dec_reuse.fetch_add(1, std::memory_order_relaxed);
						} else if (DebugEnabled()) {
							std::fprintf(stderr,
							             "[pkg] Kraken span %u chunk1 head failed rc=%d\n",
							             span.index, rc);
						}
					}
					if (!head_ok) {
						head_ok = data->Resize(span.uncompressed_length) &&
						          DecodeSpanInto(span, in, data->data());
						added   = span.uncompressed_length;
					}
					if (!head_ok) {
						ok = false;
						break;
					}
					head_pending.Resolve(data);
					std::memcpy(output + (span_begin - offset), data->data() + slice_off,
					            slice_len);
					decoded_bytes += added;
				} else if (tail_pending.active && i == tail_pending.index) {
					auto     data = std::make_shared<SpanBuffer>();
					bool     tail_ok = false;
					uint64_t added   = span.uncompressed_length;
					if (tail_prefix_only) {
						tail_ok = data->Resize(kChunkMax) &&
						          DecodeSpanPrefixInto(span, in, span.first_chunk_comp,
						                               data->data());
						if (tail_ok) {
							added = kChunkMax;
						} else {
							data->Clear();
							std::vector<uint8_t> full(span.compressed_length);
							if (!ReadOuterFile(pfs_image_file, span.compressed_offset,
							                   full.data(), full.size())) {
								ok = false;
								break;
							}
							tail_ok = data->Resize(span.uncompressed_length) &&
							          DecodeSpanInto(span, full.data(), data->data());
						}
					} else {
						constexpr uint32_t kChunkMax = 0x20000;
						if (tail_prefix && tail_prefix->length() >= kChunkMax &&
						    tail_prefix->length() < span.uncompressed_length &&
						    span.uncompressed_length > kChunkMax && span.kde == 0 &&
						    span.shuffle == 0 && span.first_chunk_comp > 0 &&
						    span.first_chunk_comp < span.compressed_length &&
						    data->Resize(span.uncompressed_length)) {
							std::memcpy(data->data(), tail_prefix->data(), kChunkMax);
							const int flags = ((span.even & 4) != 0 ? 0x02 : 0) |
							                  ((span.even & 2) != 0 ? 0x01 : 0) |
							                  ((span.odd & 4) != 0 ? 0x20 : 0) |
							                  ((span.odd & 2) != 0 ? 0x10 : 0);
							const int rc = kyty_kraken_decode_pfs_chunk1(
							    in + span.first_chunk_comp,
							    span.compressed_length - span.first_chunk_comp,
							    span.uncompressed_length, flags, data->data(),
							    data->length(), span.uncompressed_length);
							if (rc == 0) {
								tail_ok = true;
								added   = span.uncompressed_length - kChunkMax;
								Stats().dec_reuse.fetch_add(1, std::memory_order_relaxed);
							} else if (DebugEnabled()) {
								std::fprintf(stderr,
								             "[pkg] Kraken span %u chunk1 tail failed rc=%d\n",
								             span.index, rc);
							}
						}
						if (!tail_ok) {
							tail_ok = data->Resize(span.uncompressed_length) &&
							          DecodeSpanInto(span, in, data->data());
							added   = span.uncompressed_length;
						}
					}
					if (!tail_ok) {
						ok = false;
						break;
					}
					tail_pending.Resolve(data);
					std::memcpy(output + (span_begin - offset), data->data() + slice_off,
					            slice_len);
					decoded_bytes += added;
				} else {
					if (!DecodeSpanInto(span, in, output + (span_begin - offset))) {
						ok = false;
						break;
					}
					decoded_bytes += span.uncompressed_length;
				}
				produced = span_end - offset;
			}
		}
		if (stats) {
			const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
			                    std::chrono::steady_clock::now() - t0)
			                    .count();
			const uint64_t cpu_ns = ThreadCpuNowNs() - cpu_t0;
			Stats().decode_ns.fetch_add(static_cast<uint64_t>(ns), std::memory_order_relaxed);
			Stats().cpu_ns.fetch_add(cpu_ns, std::memory_order_relaxed);
			NoteCallDecode(static_cast<uint64_t>(ns), cpu_ns);
			NoteCallSpans(attempted);
			Stats().spans_decoded.fetch_add(attempted, std::memory_order_relaxed);
			Stats().decoded_bytes.fetch_add(decoded_bytes, std::memory_order_relaxed);
		}
		return produced;
	}

	// A run of whole spans that fit in the request, read with one pread and decoded straight into the caller's
	// buffer (not the cache). Returns the bytes written; 0: no whole span at offset or a failure.
	uint64_t ReadFullSpans(uint64_t offset, uint32_t size, uint8_t* output) {
		if (spans.empty() || size == 0) {
			return 0;
		}
		size_t found = 0;
		if (!FindSpanIndex(offset, &found) || offset != spans[found].uncompressed_offset) {
			return 0;
		}
		const uint32_t first     = static_cast<uint32_t>(found);
		uint32_t       count     = 0;
		uint64_t       expected  = offset;
		uint64_t       remaining = size;
		while (count < kMaxSpanRun && static_cast<size_t>(first) + count < spans.size()) {
			const auto& span = spans[first + count];
			if (span.uncompressed_offset != expected || span.uncompressed_length > remaining) {
				break;
			}
			expected += span.uncompressed_length;
			remaining -= span.uncompressed_length;
			count++;
		}
		if (count == 0) {
			return 0;
		}
		const uint32_t last = first + count - 1;
		if (!SpansContiguous(first, last)) {
			return 0;
		}
		const uint64_t compressed_offset = spans[first].compressed_offset;
		const uint64_t compressed_size =
		    spans[last].compressed_offset + spans[last].compressed_length - compressed_offset;
		thread_local std::vector<uint8_t> input;
		ThreadBufferTrim input_trim {input, kThreadInputKeep};
		if (input.size() < compressed_size) {
			input.resize(static_cast<size_t>(compressed_size));
		}
		const bool stats  = TimingEnabled();
		const auto t0     = stats ? std::chrono::steady_clock::now()
		                          : std::chrono::steady_clock::time_point {};
		const auto cpu_t0 = stats ? ThreadCpuNowNs() : 0;
		bool       ok     = ReadOuterFile(pfs_image_file, compressed_offset, input.data(),
		                                  static_cast<size_t>(compressed_size));
		if (ok) {
			PrefetchNextSpanAfter(spans[last], compressed_offset + compressed_size);
		}
		uint32_t   attempted     = 0;
		uint64_t   decoded_bytes = 0;
		if (ok) {
			const uint8_t* base = input.data();
			for (uint32_t i = first; ok && i <= last; i++) {
				const auto&    span = spans[i];
				const uint8_t* in   = base + (span.compressed_offset - compressed_offset);
				attempted++;
				if (!DecodeSpanInto(span, in, output + (span.uncompressed_offset - offset))) {
					ok = false;
					break;
				}
				decoded_bytes += span.uncompressed_length;
			}
		}
		if (stats) {
			const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
			                    std::chrono::steady_clock::now() - t0)
			                    .count();
			const uint64_t cpu_ns = ThreadCpuNowNs() - cpu_t0;
			Stats().decode_ns.fetch_add(static_cast<uint64_t>(ns), std::memory_order_relaxed);
			Stats().cpu_ns.fetch_add(cpu_ns, std::memory_order_relaxed);
			NoteCallDecode(static_cast<uint64_t>(ns), cpu_ns);
			NoteCallSpans(attempted);
			Stats().spans_decoded.fetch_add(attempted, std::memory_order_relaxed);
			Stats().decoded_bytes.fetch_add(decoded_bytes, std::memory_order_relaxed);
		}
		return ok ? expected - offset : 0;
	}

	bool ReadInner(uint64_t offset, uint32_t size, void* dst) {
		if (size == 0) {
			return true;
		}
		if (offset > total_uncompressed || size > total_uncompressed - offset) {
			return false;
		}
		auto* out = static_cast<uint8_t*>(dst);
		while (size > 0) {
			if (one_read) {
				const uint64_t n = ReadSpan(offset, size, out);
				if (n > 0 && n <= size) {
					offset += n;
					out += n;
					size -= static_cast<uint32_t>(n);
					continue;
				}
			}
			if (coalesce) {
				const uint64_t n = ReadFullSpans(offset, size, out);
				if (n > 0 && n <= size) {
					offset += n;
					out += n;
					size -= static_cast<uint32_t>(n);
					continue;
				}
			}
			size_t span_idx = 0;
			if (!FindSpanIndex(offset, &span_idx)) {
				return false;
			}
			const auto& span = spans[span_idx];
			if (offset < span.uncompressed_offset) {
				return false;
			}
			const uint32_t in_span = static_cast<uint32_t>(offset - span.uncompressed_offset);
			const uint32_t take = std::min<uint32_t>(size, span.uncompressed_length - in_span);
			auto data = GetSpan(span, in_span + take);
			if (!data) {
				return false;
			}
			// Keep the per-file sequential position moving across cache hits too; a
			// miss already prefetched this span, and the per-file last-span check
			// makes the second call a no-op.
			PrefetchNextSpanAfter(span);
			const bool copy_track = g_call_trace != nullptr;
			const auto copy_t0 = copy_track ? std::chrono::steady_clock::now()
			                                : std::chrono::steady_clock::time_point {};
			std::memcpy(out, data->data() + in_span, take);
			if (copy_track) {
				NoteCallCopy(static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - copy_t0)
				        .count()));
			}
			out += take;
			offset += take;
			size -= take;
		}
		return true;
	}

	// ---- inner PFS tree ----

	void AddNode(const std::string& path, bool is_file, uint64_t size, uint64_t id) {
		if (path.empty()) {
			return;
		}
		size_t pos = 0;
		while (true) {
			pos = path.find('/', pos);
			if (pos == std::string::npos) {
				break;
			}
			const std::string parent = path.substr(0, pos);
			if (!nodes.contains(parent)) {
				nodes[parent] = NodeRef {false, 0, 0};
				lower_paths[LowerAscii(parent)] = parent;
			}
			pos++;
		}
		nodes[path] = NodeRef {is_file, size, id};
		lower_paths[LowerAscii(path)] = path;
	}

	bool ReadInnerDirBlock(uint32_t inode_idx, uint32_t block_index, std::vector<uint8_t>* out) {
		if (inode_idx >= inner_dinodes.size()) {
			return false;
		}
		const Dinode& d = inner_dinodes[inode_idx];
		uint64_t      off;
		if (inner_kind == DinodeKind::Ppr) {
			off = static_cast<uint64_t>(d.data_offset) +
			      static_cast<uint64_t>(block_index) * inner_block_size;
		} else {
			if (block_index == 0) {
				off = static_cast<uint64_t>(d.db[0]) * inner_block_size;
			} else {
				// Only direct blocks are needed for directory listings in practice.
				if (block_index >= 12 || d.db[block_index] < 0) {
					return false;
				}
				off = static_cast<uint64_t>(d.db[block_index]) * inner_block_size;
			}
		}
		out->resize(inner_block_size);
		return ReadInner(off, inner_block_size, out->data());
	}

	struct Child {
		uint32_t    ino  = 0;
		int32_t     type = 0;
		std::string name;
	};

	bool ListInnerDir(uint32_t inode_idx, std::vector<Child>* children) {
		if (inode_idx >= inner_dinodes.size()) {
			return false;
		}
		const Dinode& d = inner_dinodes[inode_idx];
		if ((d.mode & 0x4000) == 0) {
			return false;
		}
		uint32_t nblocks;
		if (inner_kind == DinodeKind::Ppr) {
			nblocks = d.size > 0 ? static_cast<uint32_t>((d.size + inner_block_size - 1) /
			                                             inner_block_size)
			                     : 1;
			if (nblocks > 64) {
				nblocks = 64;
			}
		} else {
			nblocks = d.blocks > 0 ? d.blocks : 1;
		}
		std::vector<uint8_t> buf;
		for (uint32_t bi = 0; bi < nblocks; bi++) {
			if (!ReadInnerDirBlock(inode_idx, bi, &buf)) {
				return false;
			}
			size_t pos = 0;
			while (pos + 16 <= buf.size()) {
				const uint32_t ino  = LoadLe<uint32_t>(buf.data() + pos);
				const int32_t  type = LoadLe<int32_t>(buf.data() + pos + 4);
				const int32_t  nlen = LoadLe<int32_t>(buf.data() + pos + 8);
				const int32_t  esz  = LoadLe<int32_t>(buf.data() + pos + 12);
				if (esz == 0) {
					break;
				}
				if (esz < 16 || nlen < 0 || nlen > esz - 16 ||
				    pos + static_cast<size_t>(esz) > buf.size()) {
					return false;
				}
				std::string name(reinterpret_cast<const char*>(buf.data() + pos + 16),
				                 static_cast<size_t>(nlen));
				const auto nul = name.find('\0');
				if (nul != std::string::npos) {
					name.resize(nul);
				}
				pos += static_cast<size_t>(esz);
				if (name.empty() || name == "." || name == "..") {
					continue;
				}
				children->push_back({ino, type, std::move(name)});
			}
		}
		return true;
	}

	bool WalkInnerDir(uint32_t inode_idx, const std::string& path, int depth,
	                  std::unordered_set<uint32_t>* seen) {
		if (depth > 64 || inode_idx >= inner_dinodes.size() || !seen->insert(inode_idx).second) {
			return false;
		}
		std::vector<Child> children;
		if (!ListInnerDir(inode_idx, &children)) {
			return false;
		}
		for (auto& ch : children) {
			if (ch.ino >= inner_dinodes.size()) {
				continue;
			}
			const std::string child_path = path.empty() ? ch.name : path + "/" + ch.name;
			if (ch.type == 3) {
				AddNode(child_path, false, 0, 0);
				if (!WalkInnerDir(ch.ino, child_path, depth + 1, seen)) {
					return false;
				}
			} else if (ch.type == 2) {
				const Dinode& d = inner_dinodes[ch.ino];
				if (d.size < 0) {
					continue;
				}
				StoredFile sf;
				sf.kind        = StoredFile::Kind::Inner;
				sf.size        = static_cast<uint64_t>(d.size);
				sf.inode_flags = d.flags;
				sf.compressed  = (d.flags & 0x1) != 0;
				if (inner_kind == DinodeKind::Ppr) {
					sf.offset = static_cast<uint64_t>(d.data_offset);
				} else {
					sf.offset = static_cast<uint64_t>(d.db[0]) * inner_block_size;
				}
				const uint64_t id = files.size() + 1;
				files.push_back(sf);
				AddNode(child_path, true, sf.size, id);
			}
		}
		return true;
	}

	bool ParseInner() {
		// Locate the inner superblock: last file boundaries (metadata is usually the last file).
		auto is_sb = [&](uint64_t off) -> bool {
			if (off % kOuterBlockSize != 0 || off + 16 > total_uncompressed) {
				return false;
			}
			uint8_t probe[16] {};
			if (!ReadInner(off, 16, probe)) {
				return false;
			}
			return LoadLe<uint64_t>(probe) == 2 && LoadLe<uint64_t>(probe + 8) == kPfsMagic;
		};
		bool found = false;
		for (auto it = ident_files.rbegin(); it != ident_files.rend() && !found; ++it) {
			if ((it->type & 0x40) == 0 && is_sb(it->offset)) {
				inner_sb_offset = it->offset;
				found           = true;
			}
		}
		if (!found && is_sb(0)) {
			inner_sb_offset = 0;
			found           = true;
		}
		if (!found) {
			const uint64_t last = (total_uncompressed / kOuterBlockSize - 1) * kOuterBlockSize;
			const uint64_t lim  = last > 256ULL * 1024 * 1024 ? last - 256ULL * 1024 * 1024 : 0;
			for (uint64_t off = last; off >= lim && !found; off -= kOuterBlockSize) {
				if (is_sb(off)) {
					inner_sb_offset = off;
					found           = true;
				}
				if (off < kOuterBlockSize) {
					break;
				}
			}
		}
		if (!found) {
			if (DebugEnabled()) {
				std::fprintf(stderr, "[pkg] inner superblock not found\n");
			}
			return false;
		}
		uint8_t sb[1024];
		if (!ReadInner(inner_sb_offset, sizeof(sb), sb)) {
			return false;
		}
		PfsHeader h;
		if (!ParsePfsHeader(sb, &h)) {
			if (DebugEnabled()) {
				std::fprintf(stderr, "[pkg] inner superblock invalid\n");
			}
			return false;
		}
		inner_kind       = KindFromMode(h.mode);
		inner_block_size = h.block_size;
		if (DebugEnabled()) {
			std::fprintf(stderr,
			             "[pkg] inner sb=0x%llx mode=0x%x blocksize=0x%x dinodes=%lld "
			             "dinode_blocks=%lld inode_start=%lld\n",
			             static_cast<unsigned long long>(inner_sb_offset), h.mode, h.block_size,
			             static_cast<long long>(h.dinode_count),
			             static_cast<long long>(h.dinode_block_count),
			             static_cast<long long>(h.inode_block_start));
		}
		const size_t dsize = DinodeSize(inner_kind);
		const uint32_t per_block = inner_block_size / static_cast<uint32_t>(dsize);
		if (per_block == 0) {
			return false;
		}
		const uint64_t inode_table_off =
		    static_cast<uint64_t>(h.inode_block_start) * inner_block_size;
		const uint64_t needed_blocks =
		    (static_cast<uint64_t>(h.dinode_count) + per_block - 1) / per_block;
		const uint64_t table_blocks =
		    h.dinode_block_count > 0 ? static_cast<uint64_t>(h.dinode_block_count)
		                             : needed_blocks;
		if (inode_table_off + table_blocks * inner_block_size > total_uncompressed) {
			return false;
		}
		// Inode table blocks are packed one block at a time: per_block inodes per
		// inner_block_size block (the tail of each block is padding). Only the single
		// block case happened to look contiguous.
		inner_dinodes.resize(static_cast<size_t>(h.dinode_count));
		std::vector<uint8_t> inode_buf(inner_block_size);
		size_t               parsed = 0;
		for (uint64_t b = 0; b < table_blocks && parsed < inner_dinodes.size(); b++) {
			const uint64_t off = inode_table_off + b * inner_block_size;
			if (!ReadInner(off, inner_block_size, inode_buf.data())) {
				return false;
			}
			for (uint32_t j = 0; j < per_block && parsed < inner_dinodes.size(); j++) {
				inner_dinodes[parsed++] =
				    ParseDinode(inode_buf.data() + static_cast<size_t>(j) * dsize,
				                inner_kind);
			}
		}
		if (parsed != inner_dinodes.size()) {
			return false;
		}
		// Root inode may contain a "uroot" directory; expose that as the archive root.
		std::vector<Child> root_children;
		if (!ListInnerDir(0, &root_children)) {
			return false;
		}
		uint32_t uroot = 0;
		bool     has_uroot = false;
		for (const auto& ch : root_children) {
			if (ch.type == 3 && ch.name == "uroot") {
				uroot     = ch.ino;
				has_uroot = true;
				break;
			}
		}
		std::unordered_set<uint32_t> seen;
		if (has_uroot) {
			if (!WalkInnerDir(uroot, "", 1, &seen)) {
				return false;
			}
		} else {
			seen.insert(0);
			for (auto& ch : root_children) {
				if (ch.ino >= inner_dinodes.size()) {
					continue;
				}
				if (ch.type == 3) {
					AddNode(ch.name, false, 0, 0);
					if (!WalkInnerDir(ch.ino, ch.name, 1, &seen)) {
						return false;
					}
				} else if (ch.type == 2) {
					const Dinode& d = inner_dinodes[ch.ino];
					StoredFile    sf;
					sf.kind        = StoredFile::Kind::Inner;
					sf.size        = static_cast<uint64_t>(d.size);
					sf.inode_flags = d.flags;
					sf.compressed  = (d.flags & 0x1) != 0;
					sf.offset      = inner_kind == DinodeKind::Ppr
					                     ? static_cast<uint64_t>(d.data_offset)
					                     : static_cast<uint64_t>(d.db[0]) * inner_block_size;
					const uint64_t id = files.size() + 1;
					files.push_back(sf);
					AddNode(ch.name, true, sf.size, id);
				}
			}
		}
		if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] inner: %zu files, %zu nodes\n", files.size(),
			             nodes.size());
		}
		return !files.empty();
	}

	bool ParseCnt() {
		uint8_t hdr[0x60];
		if (cnt_offset == 0 || !ReadAt(cnt_offset, hdr, sizeof(hdr))) {
			return false;
		}
		if (hdr[0] != 0x7F || hdr[1] != 'C' || hdr[2] != 'N' || hdr[3] != 'T') {
			return false;
		}
		const uint32_t entry_count = LoadBe<uint32_t>(hdr + 0x10);
		const uint32_t table_off   = LoadBe<uint32_t>(hdr + 0x18);
		if (entry_count == 0 || entry_count > 65536) {
			return false;
		}
		std::vector<uint8_t> table(static_cast<size_t>(entry_count) * 0x20);
		if (!ReadAt(cnt_offset + table_off, table.data(), table.size())) {
			return false;
		}
		struct CntEntry {
			uint32_t id, name_off, flags1, flags2, data_off, data_size;
		};
		std::vector<CntEntry> entries(entry_count);
		for (uint32_t i = 0; i < entry_count; i++) {
			const uint8_t* e = table.data() + static_cast<size_t>(i) * 0x20;
			entries[i] = {LoadBe<uint32_t>(e + 0), LoadBe<uint32_t>(e + 4),
			              LoadBe<uint32_t>(e + 8), LoadBe<uint32_t>(e + 12),
			              LoadBe<uint32_t>(e + 16), LoadBe<uint32_t>(e + 20)};
		}
		const CntEntry* names_entry = nullptr;
		for (const auto& e : entries) {
			if (e.id == 0x0200) {
				names_entry = &e;
				break;
			}
		}
		if (names_entry == nullptr || names_entry->data_size == 0 ||
		    names_entry->data_size > (16U << 20)) {
			return false;
		}
		std::vector<uint8_t> names(names_entry->data_size);
		if (!ReadAt(cnt_offset + names_entry->data_off, names.data(), names.size())) {
			return false;
		}
		AddNode("sce_sys", false, 0, 0);
		size_t added = 0;
		for (const auto& e : entries) {
			if (e.name_off == 0 || e.name_off >= names.size()) {
				continue;
			}
			size_t end = e.name_off;
			while (end < names.size() && names[end] != 0) {
				end++;
			}
			if (end == e.name_off) {
				continue;
			}
			std::string name(reinterpret_cast<const char*>(names.data() + e.name_off),
			                 end - e.name_off);
			for (char& c : name) {
				if (c == '\\') {
					c = '/';
				}
			}
			name = NormalizePath(name);
			if (name.empty()) {
				continue;
			}
			if ((e.flags1 & 0x80000000U) != 0) {
				// Encrypted CNT entry: not readable in a debug package without its key.
				continue;
			}
			const std::string path = "sce_sys/" + name;
			StoredFile        sf;
			sf.kind   = StoredFile::Kind::Cnt;
			sf.size   = e.data_size;
			sf.offset = cnt_offset + e.data_off;
			const uint64_t id = files.size() + 1;
			files.push_back(sf);
			AddNode(path, true, sf.size, id);
			added++;
		}
		if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] CNT: %u entries, %zu named overlays\n", entry_count,
			             added);
		}
		return true;
	}
};

PkgArchive::PkgArchive(std::unique_ptr<Impl> impl): m_impl(std::move(impl)) {}
PkgArchive::~PkgArchive() = default;

std::unique_ptr<PkgArchive> PkgArchive::Open(const std::filesystem::path& path) {
	auto impl = std::make_unique<Impl>();
	impl->coalesce      = EnvFlag("KYTY_PKG_COALESCE", true);
	impl->one_read      = EnvFlag("KYTY_PKG_ONE_READ", true);
	impl->prefix_decode = EnvFlag("KYTY_PKG_PREFIX", true);
	impl->cache_adaptive = EnvFlag("KYTY_PKG_CACHE_ADAPTIVE", true);
	impl->prefetch       = EnvFlag("KYTY_PKG_PREFETCH", true);
	Stats().prefetch_on.store(impl->prefetch ? 1 : 0, std::memory_order_relaxed);
	if (!impl->io.Open(path)) {
		return {};
	}
	auto fail = [&](const char* why) -> std::unique_ptr<PkgArchive> {
		if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] open failed: %s\n", why);
		}
		return {};
	};
	int64_t size_signed = 0;
	if (!impl->io.Size(&size_signed)) {
		return fail("size");
	}
	if (size_signed < 0) {
		return fail("size");
	}
	const uint64_t file_size = static_cast<uint64_t>(size_signed);
	uint8_t        fih[0x100];
	if (!impl->ReadAt(0, fih, sizeof(fih))) {
		return fail("FIH header");
	}
	if (fih[0] != 0x7F || fih[1] != 'F' || fih[2] != 'I' || fih[3] != 'H') {
		return fail("not a finalized image (7FFIH) package");
	}
	const uint8_t signed_byte = fih[5];
	(void) signed_byte;
	uint64_t pfs_off  = LoadLe<uint64_t>(fih + 0x10);
	uint64_t pfs_size = LoadLe<uint64_t>(fih + 0x18);
	const uint64_t sb_abs = LoadLe<uint64_t>(fih + 0x20);
	impl->cnt_offset      = LoadLe<uint64_t>(fih + 0x58);
	if (pfs_off < 0x10000 || pfs_off >= file_size) {
		pfs_off = 0x10000;
	}
	if (pfs_size == 0 || pfs_size > file_size - pfs_off) {
		pfs_size = file_size - pfs_off;
	}
	auto read_outer_sb = [&](uint64_t abs, PfsHeader* h) -> bool {
		uint8_t buf[0x400];
		if (abs + sizeof(buf) > file_size || !impl->ReadAt(abs, buf, sizeof(buf))) {
			return false;
		}
		return ParsePfsHeader(buf, h);
	};
	uint64_t outer_sb_abs = sb_abs;
	if (outer_sb_abs < pfs_off || outer_sb_abs + 0x400 > file_size ||
	    !read_outer_sb(outer_sb_abs, &impl->outer_hdr)) {
		outer_sb_abs = pfs_off;
		if (!read_outer_sb(outer_sb_abs, &impl->outer_hdr)) {
			return fail("outer PFS superblock");
		}
	}
	// Plaintext/no-auth outer images have the PPRPLAIN-NOAUTH! seed marker (mode 0xD).
	static constexpr char kPlainSeed[16] = {'P', 'P', 'R', 'P', 'L', 'A', 'I', 'N',
	                                        '-', 'N', 'O', 'A', 'U', 'T', 'H', '!'};
	const bool seed_plain = std::memcmp(impl->outer_hdr.seed, kPlainSeed, 16) == 0;
	const bool mode_encrypted = (impl->outer_hdr.mode & 0x4) != 0;
	if (mode_encrypted && !seed_plain) {
		return fail("encrypted outer PFS is not supported yet (plaintext PPRPLAIN-NOAUTH! only)");
	}
	if (!impl->ParseOuter(pfs_off, pfs_size)) {
		return fail("outer PFS parsing");
	}
	if (impl->naps_file.stored_size == 0 || impl->naps_file.stored_size > (256ULL << 20)) {
		return fail("naps_pkg_layout.dat size");
	}
	std::vector<uint8_t> naps(static_cast<size_t>(impl->naps_file.stored_size));
	if (!impl->ReadOuterFile(impl->naps_file, 0, naps.data(), naps.size())) {
		return fail("read naps_pkg_layout.dat");
	}
	if (!impl->ParseNaps(naps)) {
		return fail("NAPS layout");
	}
	// The layout blob and the cblock/ublock/file-index vectors are only needed to build spans;
	// releasing them keeps roughly 80 MiB of package metadata out of the crowded-area memory budget.
	std::vector<uint8_t>().swap(naps);
	std::vector<NapsFileOffset>().swap(impl->fidx);
	std::vector<std::array<uint8_t, 10>>().swap(impl->u2c);
	std::vector<NapsCblock>().swap(impl->cbi);
	if (!impl->ParseInner()) {
		return fail("inner PFS");
	}
	// CNT metadata (param.json, icons, ...) is optional but normally present.
	if (!impl->ParseCnt()) {
		if (DebugEnabled()) {
			std::fprintf(stderr, "[pkg] warning: CNT metadata not parsed\n");
		}
	}
	if (TimingEnabled()) {
		std::vector<std::string> paths(impl->files.size() + 1);
		for (const auto& [node_path, node] : impl->nodes) {
			if (node.is_file && node.id > 0 && node.id < paths.size()) {
				paths[static_cast<size_t>(node.id)] = node_path;
			}
		}
		impl->file_stats.assign(paths.size(), nullptr);
		for (size_t i = 1; i < paths.size(); i++) {
			if (paths[i].empty()) {
				paths[i] = "file#" + std::to_string(i);
			}
			impl->file_stats[i] = RegisterPkgFileStat(paths[i]);
		}
	}
	if (DebugEnabled()) {
		std::fprintf(stderr,
		             "[pkg] decoded span cache: %zu MiB budget, readahead %s, whole-span runs %s, "
		             "cut end spans %s, first-chunk prefix %s (KYTY_PKG_CACHE_MB, KYTY_PKG_READAHEAD, "
		             "KYTY_PKG_COALESCE, KYTY_PKG_ONE_READ, KYTY_PKG_PREFIX) prefetch %s\n",
		             static_cast<size_t>(impl->cache_capacity * 0x20000ULL / (1024ULL * 1024ULL)),
		             EnvFlag("KYTY_PKG_READAHEAD", false) ? "on" : "off",
		             impl->coalesce ? "in one pread" : "span by span",
		             impl->one_read ? "in the same pread" : "each on its own",
		             impl->prefix_decode ? "on" : "off",
		             impl->prefetch ? "on" : "off");
	}
	return std::unique_ptr<PkgArchive>(new PkgArchive(std::move(impl)));
}

std::optional<PkgArchive::Entry> PkgArchive::Find(std::string_view member) const {
	const std::string key = NormalizePath(member);
	if (key.empty()) {
		return Entry {0, 0, false};
	}
	auto it = m_impl->nodes.find(key);
	if (it == m_impl->nodes.end()) {
		const auto actual = m_impl->lower_paths.find(LowerAscii(key));
		if (actual == m_impl->lower_paths.end()) {
			return {};
		}
		it = m_impl->nodes.find(actual->second);
		if (it == m_impl->nodes.end()) {
			return {};
		}
	}
	return Entry {it->second.id, it->second.size, it->second.is_file};
}

std::vector<PkgArchive::DirEntry> PkgArchive::List(std::string_view member) const {
	std::string prefix = NormalizePath(member);
	if (!prefix.empty()) {
		const auto actual = m_impl->lower_paths.find(LowerAscii(prefix));
		if (actual != m_impl->lower_paths.end()) {
			prefix = actual->second;
		}
	}
	std::vector<DirEntry> out;
	for (const auto& [path, node] : m_impl->nodes) {
		if (prefix.empty()) {
			if (path.find('/') == std::string::npos && !path.empty()) {
				out.push_back({path, node.is_file});
			}
		} else {
			if (path.size() <= prefix.size() + 1 || path.compare(0, prefix.size(), prefix) != 0 ||
			    path[prefix.size()] != '/') {
				continue;
			}
			const std::string rest = path.substr(prefix.size() + 1);
			if (rest.find('/') == std::string::npos) {
				out.push_back({rest, node.is_file});
			}
		}
	}
	std::sort(out.begin(), out.end(),
	          [](const DirEntry& a, const DirEntry& b) { return a.name < b.name; });
	return out;
}

uint64_t PkgArchive::Read(uint64_t id, uint64_t offset, uint32_t size, void* data) {
	TraceRequest(id, offset, size);
	const bool stats = StatsEnabled();
	const bool track = TimingEnabled();
	const auto wall_t0 = track ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
	const auto cpu_t0  = track ? ThreadCpuNowNs() : 0;
	const ThreadUsage usage_t0 = track ? ReadThreadUsage() : ThreadUsage {};
	CallTrace  trace;
	CallTrace* previous_trace = g_call_trace;
	if (track) {
		g_call_trace = &trace;
	}
	uint64_t result = 0;
	if (id != 0 && id <= m_impl->files.size() && data != nullptr && size != 0) {
		const auto& sf = m_impl->files[static_cast<size_t>(id - 1)];
		if (offset < sf.size) {
			const uint32_t take =
			    static_cast<uint32_t>(std::min<uint64_t>(size, sf.size - offset));
			if (sf.kind == StoredFile::Kind::Inner) {
				if (!sf.compressed && m_impl->ReadInner(sf.offset + offset, take, data)) {
					result = take;
				}
			} else if (m_impl->ReadAt(sf.offset + offset, data, take)) {
				result = take;
			}
		}
	}
	if (track) {
		g_call_trace = previous_trace;
		const ThreadUsage usage_t1 = ReadThreadUsage();
		trace.minflt = usage_t1.minflt >= usage_t0.minflt ? usage_t1.minflt - usage_t0.minflt : 0;
		trace.majflt = usage_t1.majflt >= usage_t0.majflt ? usage_t1.majflt - usage_t0.majflt : 0;
		trace.nvcsw = usage_t1.nvcsw >= usage_t0.nvcsw ? usage_t1.nvcsw - usage_t0.nvcsw : 0;
		trace.nivcsw = usage_t1.nivcsw >= usage_t0.nivcsw ? usage_t1.nivcsw - usage_t0.nivcsw : 0;
		const uint64_t wall_ns = static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(
		        std::chrono::steady_clock::now() - wall_t0)
		        .count());
		const uint64_t cpu_ns = ThreadCpuNowNs() - cpu_t0;
		PkgFileStat* fs = nullptr;
		if (id > 0 && id < m_impl->file_stats.size()) {
			fs = m_impl->file_stats[static_cast<size_t>(id)];
		}
		if (fs != nullptr) {
			fs->calls.fetch_add(1, std::memory_order_relaxed);
			fs->req_bytes.fetch_add(result, std::memory_order_relaxed);
			fs->wall_ns.fetch_add(wall_ns, std::memory_order_relaxed);
			fs->cpu_ns.fetch_add(cpu_ns, std::memory_order_relaxed);
			fs->decode_ns.fetch_add(trace.decode_ns, std::memory_order_relaxed);
			fs->decode_cpu_ns.fetch_add(trace.decode_cpu_ns, std::memory_order_relaxed);
			fs->io_ns.fetch_add(trace.io_ns, std::memory_order_relaxed);
			fs->wait_ns.fetch_add(trace.wait_ns, std::memory_order_relaxed);
			fs->copy_ns.fetch_add(trace.copy_ns, std::memory_order_relaxed);
			fs->lock_ns.fetch_add(trace.lock_ns, std::memory_order_relaxed);
			fs->minflt.fetch_add(trace.minflt, std::memory_order_relaxed);
			fs->majflt.fetch_add(trace.majflt, std::memory_order_relaxed);
			fs->nvcsw.fetch_add(trace.nvcsw, std::memory_order_relaxed);
			fs->nivcsw.fetch_add(trace.nivcsw, std::memory_order_relaxed);
			fs->spans.fetch_add(trace.spans, std::memory_order_relaxed);
			fs->cache_hits.fetch_add(trace.cache_hits, std::memory_order_relaxed);
			fs->cache_misses.fetch_add(trace.cache_misses, std::memory_order_relaxed);
			uint64_t old_max = fs->max_wall_ns.load(std::memory_order_relaxed);
			while (wall_ns > old_max &&
			       !fs->max_wall_ns.compare_exchange_weak(old_max, wall_ns,
			                                               std::memory_order_relaxed)) {
			}
			if (wall_ns >= old_max) {
				fs->max_offset.store(offset, std::memory_order_relaxed);
				fs->max_size.store(size, std::memory_order_relaxed);
				fs->max_result.store(result, std::memory_order_relaxed);
			}
			const double threshold_ms = PkgTraceThresholdMs();
			if (threshold_ms > 0.0 &&
			    static_cast<double>(wall_ns) >= threshold_ms * 1.0e6) {
				PrintSlowRead(fs->path, id, offset, size, static_cast<uint32_t>(result),
				              wall_ns, cpu_ns, trace);
			}
		}
		if (stats) {
			Stats().copy_ns.fetch_add(trace.copy_ns, std::memory_order_relaxed);
			Stats().lock_ns.fetch_add(trace.lock_ns, std::memory_order_relaxed);
			Stats().minflt.fetch_add(trace.minflt, std::memory_order_relaxed);
			Stats().majflt.fetch_add(trace.majflt, std::memory_order_relaxed);
			Stats().nvcsw.fetch_add(trace.nvcsw, std::memory_order_relaxed);
			Stats().nivcsw.fetch_add(trace.nivcsw, std::memory_order_relaxed);
		}
	}
	if (stats) {
		Stats().read_calls.fetch_add(1, std::memory_order_relaxed);
		Stats().read_bytes.fetch_add(result, std::memory_order_relaxed);
		if (result <= 4096) {
			Stats().req_le_4k.fetch_add(1, std::memory_order_relaxed);
		} else if (result <= 16384) {
			Stats().req_le_16k.fetch_add(1, std::memory_order_relaxed);
		} else if (result <= 65536) {
			Stats().req_le_64k.fetch_add(1, std::memory_order_relaxed);
		} else if (result <= 131072) {
			Stats().req_le_128k.fetch_add(1, std::memory_order_relaxed);
		} else if (result <= 262144) {
			Stats().req_le_256k.fetch_add(1, std::memory_order_relaxed);
		} else {
			Stats().req_gt_256k.fetch_add(1, std::memory_order_relaxed);
		}
		StatsMaybePrint();
	}
	return result;
}

} // namespace Common
