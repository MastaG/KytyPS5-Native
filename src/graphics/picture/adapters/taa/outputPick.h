// Which image of a TAA that writes two is the one on screen: the other is read back by its next run, as its history.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace Picture::Adapters::Taa {

class OutputPick {
public:
	// One run: where it writes, and where its history comes from.
	void Observe(const std::array<uint64_t, 2>& outputs, uint64_t history);
	// Seen in eight runs, and never the other way round. Until then the TAA must not be replaced.
	[[nodiscard]] bool   Decided() const { return shown_.load(std::memory_order_acquire) >= 0; }
	[[nodiscard]] size_t Shown() const { return shown_.load(std::memory_order_acquire) == 1 ? 1 : 0; } // the first while undecided

private:
	static constexpr int kVotes = 8;

	std::atomic<int>        shown_ {-1};
	std::mutex              mutex_; // over the rest
	std::array<uint64_t, 2> last_ {};
	std::array<int, 2>      was_history_ {}; // how often what output i had written was read back
	bool                    told_ambiguous_ = false;
};

} // namespace Picture::Adapters::Taa
