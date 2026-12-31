// The jitter of a game's TAA over the frames: standing in for one that could not be read, and refusing values that are none.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Taa {

struct Jitter {
	float x = 0, y = 0;
};

// A game's jitter is a sequence that repeats, the same floats each time. Once two rounds have been seen, a value that is missing is the one
// of a round before. The sequence can change in play (another render size, or loader/taaJitterOrder.h): with the first frame that does not go on as the round
// did, all before it is forgotten. A jump back in the sequence would else look like a round of its own. Whoever changes the round forgets it before (Forget): so
// not even the first frame of the new one, where that cannot be read, gets a place of the old one.
class JitterSequence {
public:
	// `call`: the count of the TAA's runs, missed ones included.
	void Add(uint64_t call, Jitter);
	// The value of `call`, which counts as seen from then on. Nothing: the last two rounds are not known, or not the same.
	std::optional<Jitter> Predict(uint64_t call);
	void                  Forget();

private:
	struct Sample {
		uint64_t call = ~0ull;
		Jitter   value;
	};
	static constexpr uint64_t kLongest = Facts::JitterOrder::kLongest; // calls in a round
	// Behind Forget no shorter one is believed: a few frames of the old round still come, and with the first ones of the new round they can look like one.
	static constexpr uint64_t kShortestAfter = 8;

	[[nodiscard]] const Sample* At(uint64_t call) const;
	[[nodiscard]] bool          Repeats(uint64_t call, uint64_t period) const; // the round before `call` is the one before that
	[[nodiscard]] uint64_t      RoundBefore(uint64_t call) const;              // its calls; 0: not known

	std::mutex              mutex_;
	std::array<Sample, 2 * kLongest> seen_ {}; // two rounds, which is all that is looked at
	uint64_t                first_ = 0; // of the present sequence, as far as is known
	uint64_t                round_ = 0; // its calls; 0: not known yet
	uint64_t                shortest_ = 2;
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
