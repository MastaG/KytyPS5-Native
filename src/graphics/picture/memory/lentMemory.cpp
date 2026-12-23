#include "graphics/picture/memory/lentMemory.h"

#include <algorithm>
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
	return Away() ? 0 : WholeMiB();
}

long LentMemory::WholeMiB() const {
	if (!Located()) return 0;
	if (const long given = given_.load(); given != 0) return given;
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
	given_.store(static_cast<long>(given / kMiB));
	state_.store(State::Gone, std::memory_order_release);
	LogJson("{\"event\":\"fsr3_pool\",\"demoted_mib\":%.1f,\"available_mib_before\":%ld,\"available_mib_after\":%ld}",
	        static_cast<double>(given) / static_cast<double>(kMiB), before, AvailableMiB());
}

// (The threads are not waited for: this object lives as long as the process, and a move must not hold up its end.)
void LentMemory::GiveSoon() {
	if (MiB() != 0) std::thread([this] { Give(); }).detach();
}

void LentMemory::TakeSoon(std::function<Wish()> wish) {
	State gone = State::Gone;
	if (MonoSec() < retry_at_.load(std::memory_order_acquire)) return;
	if (!state_.compare_exchange_strong(gone, State::Returning)) return;
	std::thread([this, wish = std::move(wish)] {
		switch (wish()) {
			case Wish::Unused: state_.store(State::Gone, std::memory_order_release); break;
			case Wish::Back: Take(); break;
			case Wish::NoRoom: Ends(false); break;
		}
	}).detach();
}

void LentMemory::Ends(bool whole) {
	retry_at_.store(whole ? 0 : MonoSec() + pause_, std::memory_order_release);
	pause_ = whole ? kRetrySeconds : std::min(pause_ * 2, kLongestRetry);
	state_.store(whole ? State::Here : State::Gone, std::memory_order_release);
}

// A part of it is no use: the game's passes would write their pictures into nothing where the rest should be. And that part would be missing
// where the memory is short.
void LentMemory::Take() {
	uint32_t blocks = 0;
	bool     whole  = true;
	for (const auto& r: ranges_) {
		const auto taken = ops_.take(r.first, r.second - r.first);
		blocks += taken.blocks;
		whole = whole && taken.whole;
	}
	const long available = AvailableMiB();
	if (!whole) {
		for (const auto& r: ranges_) ops_.give(r.first, r.second - r.first);
	}
	Ends(whole);
	static FirstFew tell {20};
	if (whole || tell()) {
		LogJson("{\"event\":\"fsr3_pool\",\"promoted_blocks\":%u,\"whole\":%d,\"available_mib\":%ld}", blocks, whole ? 1 : 0, available);
	}
}

} // namespace Picture::Memory
