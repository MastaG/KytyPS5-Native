#ifndef EMULATOR_SRC_COMMON_ASKCOUNT_H_
#define EMULATOR_SRC_COMMON_ASKCOUNT_H_

#include "common/liveFlags.h"

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace Common::Live {

// How often a title asks something it could ask once at start or keep polling: whether a setting behind the answer
// can usefully change while the game runs depends on it. One live.log line (with the time) at the 1st, 2nd, 10th,
// 100th ... 1,000,000th call, so at most 8 lines per counter however often the title asks.
inline void CountAsk(std::atomic<uint64_t>& n, const char* what) {
	const uint64_t c = n.fetch_add(1, std::memory_order_relaxed) + 1;
	if (c > 2 && c != 10 && c != 100 && c != 1000 && c != 10000 && c != 100000 && c != 1000000) return;
	char line[160];
	std::snprintf(line, sizeof(line), "[asks] %s: call %llu", what, static_cast<unsigned long long>(c));
	Stat(line);
}

} // namespace Common::Live

#endif /* EMULATOR_SRC_COMMON_ASKCOUNT_H_ */
