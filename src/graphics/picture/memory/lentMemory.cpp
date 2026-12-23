#include "graphics/picture/memory/lentMemory.h"

#include <thread>

#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Memory {

void LentMemory::SetRanges(std::vector<Range> ranges) {
	std::lock_guard lock(mutex_);
	if (located_.load()) return;
	ranges_ = std::move(ranges);
	located_.store(true, std::memory_order_release);
}

bool LentMemory::Located() const {
	return located_.load(std::memory_order_acquire);
}

long LentMemory::MiB() const {
	if (!Located() || Away()) return 0;
	uint64_t bytes = 0;
	for (const auto& r: ranges_) bytes += r.second - r.first;
	return static_cast<long>(bytes / kMiB);
}

void LentMemory::Give() {
	State here = State::Here;
	if (MiB() == 0 || !state_.compare_exchange_strong(here, State::Leaving)) return;
	const long before = AvailableMiB();
	uint64_t   given  = 0;
	for (const auto& r: ranges_) given += ops_.give(r.first, r.second - r.first);
	state_.store(State::Gone, std::memory_order_release);
	LogJson("{\"event\":\"fsr3_pool\",\"demoted_mib\":%.1f,\"available_mib_before\":%ld,\"available_mib_after\":%ld}",
	        static_cast<double>(given) / static_cast<double>(kMiB), before, AvailableMiB());
}

// (The threads are not waited for: this object lives as long as the process, and a move must not hold up its end.)
void LentMemory::GiveSoon() {
	if (MiB() != 0) std::thread([this] { Give(); }).detach();
}

void LentMemory::TakeSoon(std::function<bool()> still_unused) {
	State gone = State::Gone;
	if (!state_.compare_exchange_strong(gone, State::Returning)) return;
	std::thread([this, still_unused = std::move(still_unused)] {
		if (still_unused()) {
			state_.store(State::Gone, std::memory_order_release);
			return;
		}
		uint32_t blocks = 0;
		for (const auto& r: ranges_) blocks += ops_.take(r.first, r.second - r.first);
		state_.store(State::Here, std::memory_order_release);
		LogJson("{\"event\":\"fsr3_pool\",\"promoted_blocks\":%u,\"available_mib\":%ld}", blocks, AvailableMiB());
	}).detach();
}

} // namespace Picture::Memory
