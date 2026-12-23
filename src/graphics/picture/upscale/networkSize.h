// The size a network is built for, where it is built for one (Description::per_size), and when it is built again for another. That takes as long as at the start,
// so no frame of the game's waits for it: meanwhile the game's own upscaler goes on (Session::AskBuild). A game that changes its size faster than a network can be
// built, or uses one for a moment only, would have it built without end and hardly ever shown: then the new size has to last for a while first, and the player
// reads why.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

#include "graphics/picture/base/base.h"

namespace Picture::Upscale {

struct NetworkSize {
	Size        render, output;
	friend bool operator==(const NetworkSize&, const NetworkSize&) = default;

	// In one word, for an atomic. 0: none.
	[[nodiscard]] uint64_t    Packed() const { return uint64_t {render.w & 0xffffu} << 48u | uint64_t {render.h & 0xffffu} << 32u | uint64_t {output.w & 0xffffu} << 16u | (output.h & 0xffffu); }
	static constexpr NetworkSize Of(uint64_t v) {
		const auto part = [v](unsigned shift) { return static_cast<uint32_t>(v >> shift) & 0xffffu; };
		return {{part(48), part(32)}, {part(16), part(0)}};
	}
};

// One thread, but for InVain.
class SizeChanges {
public:
	static constexpr int    kWorthIt = 60; // questions that found the right size (one a frame, two where it is asked at the TAA too): the network was worth building
	static constexpr int    kAtOnce  = 2;  // builds in a row that were not, for which nobody waits
	static constexpr double kWaitSec = 0.5, kLongestSec = 8.0; // before the next one, twice as long after each

	// A frame came in this size, and the network is for another. True: it is to be built for this one now.
	bool Due(const NetworkSize& size, double now) {
		if (size != wanted_) {
			wanted_ = size;
			since_  = now;
		}
		if (builds_ >= kAtOnce) {
			in_vain_.store(true);
			if (now - since_ < std::min(kLongestSec, kWaitSec * (1 << std::min(builds_ - kAtOnce, 4)))) return false;
		}
		builds_++;
		frames_ = 0;
		return true;
	}
	void Taken() { // a frame in the network's size
		if (builds_ == 0 || ++frames_ < kWorthIt) return;
		builds_ = 0;
		in_vain_.store(false);
	}
	[[nodiscard]] bool InVain() const { return in_vain_.load(); } // any thread: the size changes too fast

private:
	NetworkSize       wanted_;
	double            since_  = 0;
	int               builds_ = 0, frames_ = 0; // since the last one that was worth it; of the last one
	std::atomic<bool> in_vain_ {false};
};

} // namespace Picture::Upscale
