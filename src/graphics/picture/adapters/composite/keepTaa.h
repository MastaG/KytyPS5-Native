// When the game's TAA has to stay although the upscaler works at the last pass.
//
// Passes between the TAA and the last one normally get a scene that is not resolved yet. Some cannot work on that: a depth of field, a blur
// behind a menu. The title's profile lists their shaders. While one of them runs, the game's TAA runs too, and the upscaler gets its result.
// What a frame does is settled at its TAA, before those passes: the first frame of such a scene is still resolved the usual way.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>

#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Composite {

class KeepTaa {
public:
	static constexpr double kHoldSeconds = 0.12; // three or four frames: the pass runs again in each frame as long as its scene lasts

	struct Use { // of the shader of a full-screen draw or of a compute dispatch
		uint64_t shader   = 0; // its address
		bool     dispatch = false;
		// the HDR last pass is the game's present one; and it was drawn, not only announced (for the log)
		bool     hdr = false, hdr_seen = false;
		uint64_t taa_frame = 0;
		double   now       = 0;
	};
	// Any recording thread, for every such pass. `act`: a listed one keeps the TAA; `log`: shaders not seen before are written down, to find
	// those that belong on the list.
	void Seen(const Use& use, const NativeUpscaler::Profiles::TitleProfile& profile, bool act, bool log);

	// A listed pass has run a moment ago.
	[[nodiscard]] bool Holds(double now) const {
		const double until = until_.load(std::memory_order_relaxed);
		return until != 0 && now < until;
	}

private:
	enum class List : uint8_t { None, Both, HdrOnly }; // HdrOnly: counts only while the HDR last pass is in use
	struct Listing {
		uint64_t hash = 0;
		List     list = List::None;
	};
	static Listing ListingOf(const NativeUpscaler::Profiles::TitleProfile& profile, uint64_t hash);
	bool           Find(const Use& use, const NativeUpscaler::Profiles::TitleProfile& profile, bool log, Listing* out);
	void           LogCandidate(const Use& use, uint64_t hash, List list);

	std::atomic<double>         until_ {0};
	std::atomic<unsigned>       told_ {0};
	std::atomic<uint32_t>       generation_ {1}; // of the map: a thread's own copy of an entry is good for one
	std::mutex                  mutex_;          // over all below
	std::map<uint64_t, Listing> shaders_;        // by address; emptied when it is full, since a game loads and unloads its code
	std::set<uint64_t>          logged_;
	bool                        log_full_ = false;
};

} // namespace Picture::Adapters::Composite
