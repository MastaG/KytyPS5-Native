// Whether something fits into memory: one rule and one margin for everyone who asks (a start, a live switch, frame generation).
#pragma once
#include <algorithm>
#include <limits>

#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

// What stays free in system memory. PPSA26344 plays with 70 to 100 MiB available and no stall; at 43 the kernel began to end programs.
constexpr long kKeepMiB = 64;
// What stays free below the GPU window's end (SystemMemory::gpu_limit).
constexpr long kKeepGpuMiB = 256;

enum class Room { Fits, NoMemory, GpuFull };

// `need`: what the newcomer takes. `given_back`: what goes back before it takes anything, without needing memory itself. Both count
// against system memory and the GPU window alike: on this board they are the same memory. An unknown figure (-1) refuses nothing.
constexpr Room Judge(const SystemMemory& now, long need, long given_back) {
	if (need < 0) return Room::Fits;
	const long more = need - given_back;
	if (now.gpu >= 0 && now.gpu_limit > 0 && now.gpu + more > now.gpu_limit - kKeepGpuMiB) return Room::GpuFull;
	if (now.available >= 0 && now.Headroom() - more < kKeepMiB) return Room::NoMemory;
	return Room::Fits;
}

// What Judge(now, need, 0) finds room for: every known `need` up to this. For those who may not read the figures themselves and get this one number instead.
constexpr long MostThatFits(const SystemMemory& now) {
	long most = std::numeric_limits<long>::max();
	if (now.gpu >= 0 && now.gpu_limit > 0) most = std::min(most, now.gpu_limit - kKeepGpuMiB - now.gpu);
	if (now.available >= 0) most = std::min(most, now.Headroom() - kKeepMiB);
	return most;
}

constexpr const char* Name(Room r) {
	return r == Room::Fits ? "fits" : r == Room::NoMemory ? "memory" : "gpu_limit";
}

} // namespace Picture::Memory
