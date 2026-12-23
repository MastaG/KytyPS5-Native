// What the board's memory looks like now, for the parts of the picture path that allocate it. All figures in MiB; -1: not known.
#pragma once
#include <string_view>

namespace Picture::Memory {

// - available: MemAvailable (free memory and reclaimable cache).
// - swappable: other programs' anonymous memory, which the kernel moves to swap as a new allocation needs it (the background goes to
//   sleep, as in any Linux session), at most the free swap. This process's own is not counted.
// - stall: the share of the last 10 s in which every task waited on memory (PSI "full" avg10): reclaim falling behind.
// - gpu / gpu_limit (when asked for): amdgpu's GTT use and size. amdgpu has no buffer shrinker here (kallsyms, 7.3.3): memory pressure
//   never swaps GPU buffers, but a full GTT evicts them, and an evicted buffer under the native rings is a GPU page fault and a board
//   reset (2026-11-09: a switch of network with frame generation on, at 13.4-13.7 of 14 GiB).
struct SystemMemory {
	long   available = -1, swappable = 0;
	double stall     = 0;
	long   gpu = -1, gpu_limit = -1;

	// What a new allocation can get: free memory, and what other programs can still give.
	constexpr long Headroom() const { return available < 0 ? -1 : available + swappable; }
};

SystemMemory ReadSystemMemory(bool with_gpu);
long         AvailableMiB(); // MemAvailable alone, for log lines

// The files' own formats, apart from reading them (tests/picture/memoryTests.cpp).
SystemMemory ParseSystemMemory(std::string_view meminfo, std::string_view self_status, std::string_view pressure);

} // namespace Picture::Memory
