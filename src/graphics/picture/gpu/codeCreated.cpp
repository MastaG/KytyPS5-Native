#include "graphics/picture/gpu/codeCreated.h"

#include <array>
#include <atomic>
#include <mutex>

namespace Picture::Gpu {
namespace {
constinit std::mutex                 g_mutex;
constinit std::array<uint64_t, 1024> g_newest {}; // by count
constinit std::atomic<uint32_t>      g_count {0}; // written under g_mutex
} // namespace

void CodeCreated(uint64_t address) {
	std::lock_guard lock(g_mutex);
	const uint32_t  n               = g_count.load(std::memory_order_relaxed);
	g_newest[n % g_newest.size()] = address;
	g_count.store(n + 1, std::memory_order_release);
}

uint32_t CodesCreated() {
	return g_count.load(std::memory_order_acquire);
}

std::optional<std::vector<uint64_t>> CodesSince(uint32_t* seen) {
	std::lock_guard       lock(g_mutex);
	const uint32_t        now = g_count.load(std::memory_order_relaxed), from = *seen;
	std::vector<uint64_t> addresses;
	*seen = now;
	if (now - from > g_newest.size()) return std::nullopt;
	for (uint32_t n = from; n != now; n++) addresses.push_back(g_newest[n % g_newest.size()]);
	return addresses;
}

} // namespace Picture::Gpu
