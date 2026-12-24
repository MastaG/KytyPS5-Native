// Memory whose owner has stopped, though the GPU may still write it: the end mark of commands that do has not come, and nobody knows whether they
// will still run. Both stages do the same with it. The mark is waited for so long; then the memory is kept: not freed, for that could be a page
// fault, which takes the GPU down. The log says so, and why. The owner can start again beside it. Both give it back when the mark comes in the end (frame
// generation also by the flips that say the same; the upscaler not with KYTY_HLX_DEFER_FREE=0, which has no marks), and it counts as kept no longer. With kMostKept of
// them kept a start that needs new memory is refused, and the player is told that only a restart of the game helps.
#pragma once
#include <cstdint>

#include "graphics/picture/base/base.h"

namespace Picture::Memory {

// The tracker of the GPU's end marks (nativeShadow.cpp, Track) gives up itself: 12 s without a mark, then up to 12 s for the ring to end. Its word
// comes first, unless KYTY_NATIVE_GPU_TIMEOUT_SEC makes it wait longer.
inline constexpr double kMarkSec = 30;

inline constexpr uint32_t kMostKept = 2; // of each owner: 133 MiB of the upscaler's images for 1440 to 2160 lines, up to 281 of a guide buffer

// `count`: how many the owner has kept, with this one.
inline void LogKept(const char* what, const char* why, uint64_t bytes, uint32_t count) {
	LogJson("{\"event\":\"memory_kept\",\"what\":\"%s\",\"why\":\"%s\",\"mib\":%llu,\"kept\":%u}", what, why,
	        static_cast<unsigned long long>((bytes + kMiB - 1) / kMiB), count);
}

} // namespace Picture::Memory
