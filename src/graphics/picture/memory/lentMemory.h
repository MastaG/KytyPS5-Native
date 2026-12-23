// Memory of the game that it does not use for a while, given back to the system and taken again: the working images of its own upscaler while
// Kyty's runs. What was in it is lost.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace Picture::Memory {

class LentMemory {
public:
	using Range = std::pair<uint64_t, uint64_t>; // guest addresses, [start, end)
	struct Ops {
		// Gives the range's memory back; reads and writes of it go nowhere from then on. The bytes given back.
		uint64_t (*give)(uint64_t va, uint64_t bytes) = nullptr;
		// Puts memory behind the range again, all zero. The blocks brought back.
		uint32_t (*take)(uint64_t va, uint64_t bytes) = nullptr;
	};
	explicit LentMemory(Ops ops): ops_(ops) {}

	// Where the memory is, once it is known. A second call changes nothing.
	void               SetRanges(std::vector<Range> ranges);
	[[nodiscard]] bool Located() const;
	// What a Give would bring; 0 while it is away or not located.
	[[nodiscard]] long MiB() const;
	// It is away, or on its way there or back: nothing of the game may use it.
	[[nodiscard]] bool Away() const { return state_.load(std::memory_order_acquire) != State::Here; }

	// Both take the memory system's lock and can wait for the GPU: not on a thread that translates, marks or presents. Each does nothing when
	// there is nothing to move, or a move is under way.
	void Give();
	void GiveSoon(); // on a thread of its own
	// Takes it back on a thread of its own, unless `still_unused` (asked there first; it may wait) says true.
	void TakeSoon(std::function<bool()> still_unused);

private:
	enum class State : int { Here, Leaving, Gone, Returning };

	Ops                ops_;
	mutable std::mutex mutex_;
	std::vector<Range> ranges_; // under mutex_ until located_, constant after
	std::atomic<bool>  located_ {false};
	std::atomic<State> state_ {State::Here};
};

} // namespace Picture::Memory
