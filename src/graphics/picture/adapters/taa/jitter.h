// The jitter of a game's TAA over the frames: standing in for one that could not be read, and refusing values that are none.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace Picture::Adapters::Taa {

struct Jitter {
	float x = 0, y = 0;
};

// A game's jitter is a sequence that repeats, the same floats each time. Once two rounds have been seen, a value that is missing is the one
// of a round before.
class JitterSequence {
public:
	// `call`: the count of the TAA's runs, missed ones included.
	void Add(uint64_t call, Jitter);
	// The value of `call`, which counts as seen from then on. Nothing: the last two rounds are not known, or not the same.
	std::optional<Jitter> Predict(uint64_t call);

private:
	struct Sample {
		uint64_t call = ~0ull;
		Jitter   value;
	};
	static constexpr uint64_t kLongest = 32; // calls in a round

	[[nodiscard]] const Sample* At(uint64_t call) const;
	[[nodiscard]] bool          Repeats(uint64_t call, uint64_t period) const; // the round before `call` is the one before that

	std::mutex              mutex_;
	std::array<Sample, 128> seen_ {};
};

// A path to the jitter that leads elsewhere (a table laid out in another way) gives values of many pixels, frame after frame. The TAA then
// stays the game's.
class JitterGuard {
public:
	// Render pixels. Nothing: it can be a jitter. Else why not, in words that stay the same while the values go on being none.
	std::optional<std::string> Refuses(Jitter pixels);
	// So many frames in a row that the player is told.
	[[nodiscard]] bool Lasting() const { return in_a_row_.load(std::memory_order_relaxed) >= kLasting; }

private:
	static constexpr unsigned kLasting = 120;

	std::atomic<unsigned> in_a_row_ {0};
	std::mutex            mutex_;
	std::string           why_; // under mutex_
};

} // namespace Picture::Adapters::Taa
