// Whether the game's own TAA stays although the upscaler works later, at the last pass: a pass between them may need a picture that is resolved
// already. A depth of field, for one, spreads the jitter of a frame that is not.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/shaderClasses.h"

namespace Picture::Adapters::Taa {

class KeepTaa {
public:
	struct Rules {
		bool always = false;
		// The passes by the hash of their code: a full-screen draw's pixel shader, or a compute shader. `hdr_passes` count only while the
		// game's HDR last pass is the one in use.
		bool                  by_pass = false; // the lists are followed
		std::vector<uint64_t> passes {}, hdr_passes {};
		// Every such shader is logged once, to find the ones for the lists: at most 1024, then the log says so.
		bool log = false;
	};
	struct Now {
		bool     hdr           = false;
		bool     hdr_from_pass = false; // told by a last pass that ran, not only by the display mode
		uint64_t taa_runs      = 0;
	};
	explicit KeepTaa(Rules rules): rules_(std::move(rules)) {}

	// Whether Saw does anything: it is meant for every full-screen draw and dispatch of the game.
	[[nodiscard]] bool Watching() const { return rules_.log || (rules_.by_pass && !(rules_.passes.empty() && rules_.hdr_passes.empty())); }
	void               Saw(uint64_t shader, bool dispatch, const Now&);

	[[nodiscard]] bool Always() const { return rules_.always; }
	// To be asked once a frame, at its TAA: a listed pass that ran a moment ago will run in this frame too. The answer changes with time, so
	// what follows in the frame has to use the one given there.
	[[nodiscard]] bool NextFrame() const;

private:
	enum class List : uint8_t { None, Both, Hdr };
	struct Listing {
		uint64_t hash = 0; // of a listed one
		List     list = List::None;
	};
	[[nodiscard]] Listing ListingOf(uint64_t hash) const;
	void                  LogCandidate(uint64_t shader, uint64_t hash, List list, bool dispatch, const Now&, LogLater& say);

	const Rules                 rules_;
	Gpu::ShaderClasses<Listing> listings_ {4096};
	std::atomic<double>         until_ {0}; // the game's TAA stays until then
	std::atomic<unsigned>       told_ {0};

	std::mutex         log_mutex_; // over the rest
	std::set<uint64_t> logged_;
	bool               log_full_ = false;
};

} // namespace Picture::Adapters::Taa
