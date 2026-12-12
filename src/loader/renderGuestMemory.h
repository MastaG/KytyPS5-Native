#ifndef KYTY_LOADER_RENDER_GUEST_MEMORY_H_
#define KYTY_LOADER_RENDER_GUEST_MEMORY_H_

#include "kernel/memory.h"

#include <cstddef>
#include <cstdint>

#if defined(__linux__)
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

// Guest memory for the live Render resolution backends' workers (renderDrsBounds.cpp, renderFixedTier.cpp), off the
// guest's threads. With the GEM backing (the BC-250's native GPU path), guest direct memory is mapped from amdgpu buffer
// objects: process_vm_readv / writev cannot reach those mappings (EFAULT: get_user_pages does not take PFN mappings),
// so the bytes go through the backing's own alias of the same memory (kernel/memory.h GuestAliasSpan), else the guest
// address itself (module data, flexible memory). process_vm_* either way: a bad address or a write-protected alias is
// an error, not a crash. Found on the box 2026-12-11: Saros's cvar data on the heap (0x114007cbf0) read fine through
// /proc/<pid>/mem but never through process_vm_readv, so the backend waited forever.
//
// Program and runtime memory held by the GEM backing past the physical memory (memory.cpp ProgramBacking: module data,
// heaps) is a buffer-object mapping too. Seen on the box 2026-12-12: Saros's cvar objects at 0x9093152d0 (module data,
// a rw-s mapping of /dev/dri/renderD128) held the data pointer 0x114007cbf0 and the bounds 41.666 / 60, read through
// /proc/<pid>/mem from outside, while the backend logged "data at 0x0 / 0x0, NOT READABLE" for 120 s; Astro Bot's
// settings pointer never became readable either (the old path read through the alias). So the guest's own address is
// read and written through /proc/self/mem first: /proc/<pid>/mem reaches buffer-object mappings through the driver's
// vm access method (TTM) without giving the guest mapping CPU page tables, and it is the memory the game itself sees.
// The alias path (process_vm_*) stays as the fallback; the alias is never written through /proc/self/mem, so its write
// protection after a promotion stays an error. Diagnostics, once each: the first failure of each path, and the first
// read whose alias bytes differ from the guest's.
namespace Loader::RenderGuestMemory {

#if defined(__linux__)
inline int ProcSelfMem() {
	static std::atomic<int> fd {-2};
	int                     f = fd.load(std::memory_order_acquire);
	if (f == -2) {
		const int opened = ::open("/proc/self/mem", O_RDWR | O_CLOEXEC);
		int       expect = -2;
		if (fd.compare_exchange_strong(expect, opened, std::memory_order_acq_rel)) {
			f = opened;
		} else {
			if (opened >= 0) ::close(opened);
			f = expect;
		}
	}
	return f;
}
#endif

inline bool Copy(uint64_t va, void* buf, size_t n, bool write) {
#if defined(__linux__)
	if (va < 0x10000 || va > 0x7fffffffffffULL || n == 0) return false;
	const int fd = ProcSelfMem();
	ssize_t   p  = -1;
	if (fd >= 0) p = write ? ::pwrite(fd, buf, n, static_cast<off_t>(va)) : ::pread(fd, buf, n, static_cast<off_t>(va));
	const int mem_errno = errno;
	uint64_t       span     = 0;
	uint8_t* const alias    = Libs::LibKernel::Memory::GuestAliasSpan(va, n, &span);
	const bool     on_alias = alias != nullptr && span >= n;
	static std::atomic<int> logged {0};
	const auto              once = [](int bit) { return (logged.fetch_or(1 << bit) & (1 << bit)) == 0; };
	if (p == static_cast<ssize_t>(n)) {
		if (!write && on_alias && n <= 64 && once(0)) {
			uint8_t tmp[64];
			iovec   local {tmp, n}, remote {alias, n};
			const ssize_t r = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
			::printf("render guest memory: first read at 0x%llx (%zu bytes): /proc/self/mem ok; through the alias %s\n",
			         static_cast<unsigned long long>(va), n,
			         r != static_cast<ssize_t>(n) ? std::strerror(errno) : std::memcmp(tmp, buf, n) == 0 ? "the same bytes" : "DIFFERENT bytes");
			std::fflush(stdout);
		}
		return true;
	}
	if (once(write ? 1 : 2)) {
		::printf("render guest memory: %s of %zu bytes at 0x%llx through /proc/self/mem failed (%s); trying %s\n", write ? "write" : "read", n,
		         static_cast<unsigned long long>(va), fd < 0 ? "not open" : std::strerror(mem_errno), on_alias ? "the alias" : "the guest address");
		std::fflush(stdout);
	}
	void* const at = on_alias ? static_cast<void*>(alias) : reinterpret_cast<void*>(va);
	iovec       local {buf, n}, remote {at, n};
	const ssize_t r = write ? process_vm_writev(getpid(), &local, 1, &remote, 1, 0) : process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
	return r == static_cast<ssize_t>(n);
#else
	(void)va, (void)buf, (void)n, (void)write;
	return false;
#endif
}

inline bool Read(uint64_t va, void* dst, size_t n) {
	return Copy(va, dst, n, false);
}

inline bool Write(uint64_t va, const void* src, size_t n) {
	return Copy(va, const_cast<void*>(src), n, true);
}

} // namespace Loader::RenderGuestMemory

#endif /* KYTY_LOADER_RENDER_GUEST_MEMORY_H_ */
