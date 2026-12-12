#ifndef KYTY_LOADER_RENDER_GUEST_MEMORY_H_
#define KYTY_LOADER_RENDER_GUEST_MEMORY_H_

#include "kernel/memory.h"

#include <cstddef>
#include <cstdint>

#if defined(__linux__)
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
namespace Loader::RenderGuestMemory {

inline bool Copy(uint64_t va, void* buf, size_t n, bool write) {
#if defined(__linux__)
	if (va < 0x10000 || va > 0x7fffffffffffULL || n == 0) return false;
	uint64_t       span  = 0;
	uint8_t* const alias = Libs::LibKernel::Memory::GuestAliasSpan(va, n, &span);
	void* const    at    = alias != nullptr && span >= n ? static_cast<void*>(alias) : reinterpret_cast<void*>(va);
	iovec          local {buf, n}, remote {at, n};
	const ssize_t  r = write ? process_vm_writev(getpid(), &local, 1, &remote, 1, 0) : process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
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
