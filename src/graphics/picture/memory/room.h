// Whether something fits into memory: one rule and one margin for everyone who asks (a start, a live switch, frame generation).
#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>

#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

// What stays free in system memory, of what is available now. What only swapping can free is no room: PPSA10112 with HLX FSR 4 at 4K (2026-12-23) had 659
// available and 111 swappable for 677; 55 were left, and the system stood still for up to 109 s at a time, with swap to spare. Of that day's starts those that
// had 127 MiB or more left by this count kept at least 79 in play and ran well; those with 5 or less went down to 34 to 48.
//
// No margin for what the game takes after this question: PPSA03671 took up to 754 MiB more, PPSA07631 up to 431, PPSA26344 25 to 146. One for the first two
// would refuse the last, which has 127 to 244 left at its start and runs well.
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
	if (now.available >= 0 && now.available - more < kKeepMiB) return Room::NoMemory;
	return Room::Fits;
}

// What Judge(now, need, 0) finds room for: every known `need` up to this. For those who may not read the figures themselves and get this one number instead.
constexpr long MostThatFits(const SystemMemory& now) {
	long most = std::numeric_limits<long>::max();
	if (now.gpu >= 0 && now.gpu_limit > 0) most = std::min(most, now.gpu_limit - kKeepGpuMiB - now.gpu);
	if (now.available >= 0) most = std::min(most, now.available - kKeepMiB);
	return most;
}

// What a run of an upscaler was counted at (image-options.json, a bench without a game), and what its end has brought back. 0: none was measured.
struct Took {
	int32_t counted = 0, measured = 0;
};
// Less than half of the count is no measure: something else took memory at that moment.
constexpr Took Measured(long counted, long brought_back) {
	return counted > 0 && brought_back * 2 >= counted ? Took {static_cast<int32_t>(counted), static_cast<int32_t>(brought_back)} : Took {};
}
// What the next run of the same upscaler takes: for its start and for the menu's rows alike, which have the count from the same table. `need` below 0, not known, stays.
// Beside a game it is less than on the bench: FSR 3.1 from 1080 to 1440 is counted at 240 and brought 160 to 175
// back in six ends (PPSA26344, PPSA38500, 2026-12-23). A restart asked for the bench's figure is refused in the very memory that the upscaler ran in: with 87
// available beside it, 247 without.
constexpr long CountedAgain(long need, const Took& last) {
	if (need < 0 || last.measured == 0) return need;
	return std::min(need, last.measured + std::max(0L, need - last.counted));
}

constexpr const char* Name(Room r) {
	return r == Room::Fits ? "fits" : r == Room::NoMemory ? "memory" : "gpu_limit";
}

} // namespace Picture::Memory
