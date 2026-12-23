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
		// Puts memory behind the range again, all zero.
		struct Taken {
			uint32_t blocks = 0;     // brought back, for the log
			bool     whole  = false; // there is memory behind all of the range now
		};
		Taken (*take)(uint64_t va, uint64_t bytes) = nullptr;
	};
	explicit LentMemory(Ops ops): ops_(ops) {}

	// Where the memory is, once it is known. A second call changes nothing.
	void               SetRanges(std::vector<Range> ranges);
	[[nodiscard]] bool Located() const;
	// What a Give would bring; 0 while it is away or not located.
	[[nodiscard]] long MiB() const;
	[[nodiscard]] long WholeMiB() const; // what a Take needs, wherever it is now: what the last Give brought; before one, all of the ranges. 0: not located
	// It is away, or on its way there or back: nothing of the game may use it.
	[[nodiscard]] bool Away() const { return state_.load(std::memory_order_acquire) != State::Here; }

	// Both take the memory system's lock and can wait for the GPU: not on a thread that translates, marks or presents. Each does nothing when
	// there is nothing to move, or a move is under way.
	void Give();
	void GiveSoon(); // on a thread of its own
	enum class Wish : uint8_t {
		Unused, // still, or again
		Back,
		NoRoom, // it is wanted, and there is too little memory for it: as a try that has failed
	};
	// Takes it back on a thread of its own, if `wish` (asked there first; it may wait) says so. All of it or nothing: when the system has too
	// little, what came is given back, and for kRetrySeconds the calls do nothing: twice as long after each failure in a row, at most
	// kLongestRetry, since a try takes a large part of the little there is.
	static constexpr double kRetrySeconds = 2.0, kLongestRetry = 16.0;
	void                    TakeSoon(std::function<Wish()> wish);
	// The last try to take it back has failed so.
	[[nodiscard]] bool Short() const { return retry_at_.load(std::memory_order_acquire) != 0; }

private:
	enum class State : int { Here, Leaving, Gone, Returning };
	void Take();
	void Ends(bool whole);

	Ops                 ops_;
	mutable std::mutex  mutex_;
	std::vector<Range>  ranges_; // under mutex_ until located_, constant after
	std::atomic<bool>   located_ {false};
	std::atomic<long>   given_ {0}; // MiB: memory goes in blocks, and one that the ranges only touch stays
	std::atomic<State>  state_ {State::Here};
	std::atomic<double> retry_at_ {0}; // 0: the last try did not fail
	double              pause_ = kRetrySeconds; // after the next failure; whoever moves the memory has it
};

} // namespace Picture::Memory
