#include "graphics/picture/gpu/guestRead.h"

#include "graphics/picture/base/base.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>

namespace Picture::Gpu {
namespace {
using Try = GuestBacking::Try;
constinit GuestBacking g_backing; // (constant-initialised: a value set while other files are initialised stays)
} // namespace
void SetGuestBacking(const GuestBacking& backing) { g_backing = backing; }

thread_local bool t_blocking_reads = false;
thread_local bool t_no_retry       = false;

// ---- Guest reads (same bounded reader as the verified FSR3 host capture) ----------------------
bool Read(uint64_t va, void* dst, size_t n) {
	if (va < 0x10000 || va > 0x7fffffffffffULL || n > 0x10000) {
		return false;
	}
	if (g_backing.copy != nullptr && g_backing.copy(va, dst, n)) {
		return true;
	}
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}
// Guest reads on the translator thread: never wait for GemBacking's lock (its holder may wait on GPU work the
// translator still owes). Busy lock: this frame keeps the title's TAA.
thread_local ReadCache* t_read_cache = nullptr;
ReadCacheScope::ReadCacheScope(): prev(t_read_cache) { t_read_cache = &c; }
ReadCacheScope::~ReadCacheScope() { t_read_cache = prev; }
bool ReadCacheScope::Add(uint64_t va, uint32_t n) {
	if (n == 0 || n > sizeof(c.b[0].data) || c.count >= 3) return false;
	ReadBlock& b = c.b[c.count];
	if (TryRead(va, b.data, n) != n) return false;
	b.va = va;
	b.n  = n;
	c.count++;
	return true;
}
size_t TryRead(uint64_t va, void* dst, size_t n) {
	if (va < 0x10000 || va > 0x7fffffffffffULL || n > 0x10000) return 0;
	if (const ReadCache* c = t_read_cache) {
		for (unsigned i = 0; i < c->count; i++) {
			const ReadBlock& b = c->b[i];
			if (va >= b.va && va + n <= b.va + b.n) {
				std::memcpy(dst, b.data + (va - b.va), n);
				return n;
			}
		}
	}
	if (t_blocking_reads) {
		// (the calibration's snapshot thread) /proc/self/mem first: TTM's vm access, no GemBacking lock; then the lock
		static const int memfd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
		if (memfd >= 0 && pread(memfd, dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n)) return n;
		return Read(va, dst, n) ? n : 0;
	}
	const auto got = g_backing.try_copy != nullptr ? g_backing.try_copy(va, dst, n) : Try::None;
	if (got == Try::Copied) return n;
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n)) return n;
	// (table_bicubic_v1) GPU memory while GemBacking's lock is busy: /proc/self/mem reads through the mapping's own vm
	// access (TTM: page by page, under the buffer's reservation only), without that lock; unmapped memory is an error.
	if (g_backing.proc_mem_when_busy != nullptr && g_backing.proc_mem_when_busy()) { // (diagnostic: slow on the translator)
		static const int memfd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
		static std::atomic<uint64_t> served {0}, failed {0};
		if (memfd >= 0 && pread(memfd, dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n)) {
			const uint64_t s = served.fetch_add(1, std::memory_order_relaxed) + 1;
			if (s == 1 || s % 50000 == 0) LogJson("{\"event\":\"guest_read_procmem\",\"served\":%llu,\"failed\":%llu}", static_cast<unsigned long long>(s),
			                                      static_cast<unsigned long long>(failed.load()));
			return n;
		}
		if (memfd >= 0 && failed.fetch_add(1, std::memory_order_relaxed) == 0) {
			LogJson("{\"event\":\"guest_read_procmem\",\"first_failure_errno\":%d,\"va\":\"0x%llx\",\"bytes\":%zu}", errno, static_cast<unsigned long long>(va), n);
		}
	}
	// GPU memory while GemBacking's lock is held (the open-world title's streaming holds it much of the time: 60 % of its TAA
	// captures lost a read, and the frame then kept the title's TAA): retry for a bounded while. Bounded, never a
	// wait: the holder may be waiting on GPU work this thread still owes.
	if (got != Try::None && !t_no_retry) {
		static std::atomic<uint64_t> retried {0}, recovered {0};
		retried.fetch_add(1, std::memory_order_relaxed);
		const double deadline = MonoSec() + 1.5e-3;
		do {
			for (int i = 0; i < 64; ++i) __builtin_ia32_pause();
			if (g_backing.try_copy(va, dst, n) == Try::Copied) {
				const uint64_t r = recovered.fetch_add(1, std::memory_order_relaxed) + 1;
				if (r == 1 || r % 20000 == 0) {
					LogJson("{\"event\":\"guest_read_retry\",\"retried\":%llu,\"recovered\":%llu}",
					        static_cast<unsigned long long>(retried.load()), static_cast<unsigned long long>(r));
				}
				return n;
			}
		} while (MonoSec() < deadline);
	}
	return 0;
}
// Address of the value at the end of `path`: ud pair -> pointer loads -> final offset (48-bit addresses).
bool ResolvePath(const uint32_t* ud, uint32_t have, const Path& path, uint64_t* out) {
	if (!path.Valid() || path.inline_ud || path.ud + 1 >= 32 || (have >> path.ud & 3u) != 3u) return false;
	uint64_t ptr = (static_cast<uint64_t>(ud[path.ud]) | (static_cast<uint64_t>(ud[path.ud + 1]) << 32u)) & 0xffffffffffffull;
	for (size_t i = 0; i + 1 < path.offs.size(); i++) {
		uint32_t two[2] {};
		if (ptr < 0x10000 || TryRead(ptr + path.offs[i], two, 8) != 8) return false;
		ptr = (static_cast<uint64_t>(two[0]) | (static_cast<uint64_t>(two[1]) << 32u)) & 0xffffffffffffull;
	}
	if (ptr < 0x10000) return false;
	*out = ptr + path.offs.back();
	return true;
}
// `n` bytes at the end of `path`: through its pointer loads, or (inline path) from the user data registers themselves.
bool ReadPath(const uint32_t* ud, uint32_t have, const Path& path, void* dst, size_t n, uint64_t* where) {
	if (path.inline_ud) {
		const uint32_t words = static_cast<uint32_t>((n + 3) / 4);
		if (path.ud + words > 32 || words == 0) return false;
		const uint32_t need = ((words >= 32 ? 0xffffffffu : ((1u << words) - 1u)) << path.ud);
		if ((have & need) != need) return false;
		std::memcpy(dst, ud + path.ud, n);
		if (where != nullptr) *where = 0;
		return true;
	}
	uint64_t at = 0;
	if (!ResolvePath(ud, have, path, &at) || TryRead(at, dst, n) != n) return false;
	if (where != nullptr) *where = at;
	return true;
}
// The same hash as the pass capture (nativePassCapture.cpp CodeHash): FNV-1a 64 over the first 64 code dwords.
// A shader Kyty patched runs from its copy, which is not the title's memory: its hash is the title's own code's, kept
// when the copy was made, so a profile's hash still matches and no guest read is tried (one that fails retries for
// 1.5 ms, and at every dispatch of a patched shader that cost the open-world title ~150 ms a frame).
uint64_t CodeHash64(uint64_t code) {
	if (uint64_t h = 0; g_backing.patched_hash != nullptr && g_backing.patched_hash(code, &h)) return h;
	uint32_t w[64] {};
	if (TryRead(code, w, sizeof(w)) != sizeof(w)) return 0;
	uint64_t h = 0xcbf29ce484222325ull;
	for (uint32_t x: w) h = (h ^ x) * 0x100000001b3ull;
	return h;
}

} // namespace Picture::Gpu
