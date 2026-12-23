#include "graphics/picture/gpu/guestRead.h"

#include "graphics/picture/base/base.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <sys/uio.h>
#include <unistd.h>

namespace Picture::Gpu {
namespace {
using Try = GuestBacking::Try;

constexpr uint64_t kFirst = 0x10000, kLast = 0x7fffffffffffull;
constexpr size_t   kMostBytes    = 0x10000;
constexpr double   kRetrySeconds = 1.5e-3;
constexpr uint64_t kAddressBits  = 0xffffffffffffull; // a guest pointer has 48; the bits above can hold a descriptor's other fields

// Constant-initialised, so that a backing set while other files' statics are initialised is not overwritten by this file's.
constinit GuestBacking g_backing;

thread_local bool            t_blocking_reads = false;
thread_local bool            t_single_attempt = false;
thread_local const Prefetch* t_prefetch       = nullptr;

bool InBounds(uint64_t va, size_t n) {
	return va >= kFirst && va <= kLast && n <= kMostBytes;
}

bool ReadOrdinary(uint64_t va, void* dst, size_t n) { // no lock; fails on a GPU buffer
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}

// /proc/self/mem reads GPU buffers too: through the mapping's own access function, page by page, holding only that buffer's reservation.
int SelfMem() {
	static const int fd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
	return fd;
}
bool ReadSelfMem(uint64_t va, void* dst, size_t n) {
	return SelfMem() >= 0 && pread(SelfMem(), dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n);
}

bool ReadSelfMemCounted(uint64_t va, void* dst, size_t n) {
	static std::atomic<uint64_t> served {0}, failed {0};
	if (SelfMem() < 0) return false;
	if (ReadSelfMem(va, dst, n)) {
		const uint64_t s = served.fetch_add(1, std::memory_order_relaxed) + 1;
		if (s == 1 || s % 50000 == 0) {
			LogJson("{\"event\":\"guest_read_procmem\",\"served\":%llu,\"failed\":%llu}", static_cast<unsigned long long>(s),
			        static_cast<unsigned long long>(failed.load()));
		}
		return true;
	}
	if (failed.fetch_add(1, std::memory_order_relaxed) == 0) {
		LogJson("{\"event\":\"guest_read_procmem\",\"first_failure_errno\":%d,\"va\":\"0x%llx\",\"bytes\":%zu}", errno,
		        static_cast<unsigned long long>(va), n);
	}
	return false;
}

// A title that streams holds the lock much of the time: with one attempt a read, 60 % of one title's TAA captures failed, and each such
// frame kept the title's own TAA. Attempts for a bounded while, never a wait: the holder may need work from this thread.
bool Retry(uint64_t va, void* dst, size_t n) {
	static std::atomic<uint64_t> retried {0}, recovered {0};
	retried.fetch_add(1, std::memory_order_relaxed);
	const double deadline = MonoSec() + kRetrySeconds;
	do {
		for (int i = 0; i < 64; ++i) __builtin_ia32_pause();
		if (g_backing.try_copy(va, dst, n) == Try::Copied) {
			const uint64_t r = recovered.fetch_add(1, std::memory_order_relaxed) + 1;
			if (r == 1 || r % 20000 == 0) {
				LogJson("{\"event\":\"guest_read_retry\",\"retried\":%llu,\"recovered\":%llu}", static_cast<unsigned long long>(retried.load()),
				        static_cast<unsigned long long>(r));
			}
			return true;
		}
	} while (MonoSec() < deadline);
	return false;
}

uint64_t Pointer(const uint32_t (&dwords)[2]) {
	return (static_cast<uint64_t>(dwords[0]) | (static_cast<uint64_t>(dwords[1]) << 32u)) & kAddressBits;
}
} // namespace

void SetGuestBacking(const GuestBacking& backing) {
	g_backing = backing;
}

BlockingReads::BlockingReads(): prev_(t_blocking_reads) {
	t_blocking_reads = true;
}
BlockingReads::~BlockingReads() {
	t_blocking_reads = prev_;
}
SingleAttempt::SingleAttempt(): prev_(t_single_attempt) {
	t_single_attempt = true;
}
SingleAttempt::~SingleAttempt() {
	t_single_attempt = prev_;
}

Prefetch::Prefetch(): prev_(t_prefetch) {
	t_prefetch = this;
}
Prefetch::~Prefetch() {
	t_prefetch = prev_;
}
bool Prefetch::Add(uint64_t va, uint32_t n) {
	if (n == 0 || n > sizeof(Block::data) || count_ >= std::size(blocks_)) return false;
	Block& b = blocks_[count_];
	if (TryRead(va, b.data, n) != n) return false;
	b.va = va;
	b.n  = n;
	count_++; // (only now: a read made meanwhile must not find it)
	return true;
}
const uint8_t* Prefetch::Find(uint64_t va, size_t n) const {
	for (unsigned i = 0; i < count_; i++) {
		const Block& b = blocks_[i];
		if (va >= b.va && va + n <= b.va + b.n) return b.data + (va - b.va);
	}
	return nullptr;
}

bool Read(uint64_t va, void* dst, size_t n) {
	if (!InBounds(va, n)) return false;
	if (g_backing.copy != nullptr && g_backing.copy(va, dst, n)) return true;
	return ReadOrdinary(va, dst, n);
}

size_t TryRead(uint64_t va, void* dst, size_t n) {
	if (!InBounds(va, n)) return 0;
	if (t_prefetch != nullptr) {
		if (const uint8_t* p = t_prefetch->Find(va, n); p != nullptr) {
			std::memcpy(dst, p, n);
			return n;
		}
	}
	if (t_blocking_reads) return ReadSelfMem(va, dst, n) || Read(va, dst, n) ? n : 0; // (without the lock where that is possible)
	const Try got = g_backing.try_copy != nullptr ? g_backing.try_copy(va, dst, n) : Try::NoBacking;
	if (got == Try::Copied || ReadOrdinary(va, dst, n)) return n;
	if (g_backing.proc_mem_when_busy != nullptr && g_backing.proc_mem_when_busy() && ReadSelfMemCounted(va, dst, n)) return n;
	return got == Try::NotNow && !t_single_attempt && Retry(va, dst, n) ? n : 0;
}

bool ResolvePath(const uint32_t* ud, uint32_t have, const Path& path, uint64_t* out) {
	if (!path.Valid() || path.inline_ud || path.ud + 1 >= 32 || (have >> path.ud & 3u) != 3u) return false;
	uint64_t ptr = Pointer({ud[path.ud], ud[path.ud + 1]});
	for (size_t i = 0; i + 1 < path.offs.size(); i++) {
		uint32_t next[2] {};
		if (ptr < kFirst || TryRead(ptr + path.offs[i], next, sizeof(next)) != sizeof(next)) return false;
		ptr = Pointer(next);
	}
	if (ptr < kFirst) return false;
	*out = ptr + path.offs.back();
	return true;
}

bool ReadPath(const uint32_t* ud, uint32_t have, const Path& path, void* dst, size_t n, uint64_t* where) {
	if (path.inline_ud) {
		const uint32_t words = static_cast<uint32_t>((n + 3) / 4);
		if (path.ud + words > 32 || words == 0) return false;
		const uint32_t need = (words >= 32 ? 0xffffffffu : (1u << words) - 1u) << path.ud;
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

// A patched copy is Kyty's memory, not the title's, and its code differs: the hash kept when it was made is the title's, so profiles still
// match. Asked first, because a read of the copy fails only after its retries: at every dispatch of such a shader that came to 150 ms a frame.
// nativePassCapture.cpp computes the same hash for the captures that profiles are made from: the two must agree.
uint64_t CodeHash64(uint64_t code) {
	if (uint64_t h = 0; g_backing.patched_hash != nullptr && g_backing.patched_hash(code, &h)) return h;
	uint32_t dwords[64] {};
	if (TryRead(code, dwords, sizeof(dwords)) != sizeof(dwords)) return 0;
	uint64_t h = 0xcbf29ce484222325ull;
	for (uint32_t x: dwords) h = (h ^ x) * 0x100000001b3ull;
	return h;
}

bool NeverHashed(uint64_t code) {
	uint64_t h = 0;
	return g_backing.patched_hash != nullptr && g_backing.patched_hash(code, &h) && h == 0;
}

} // namespace Picture::Gpu
