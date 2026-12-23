// Whose guides belong to a flip, by the boundary before it on the GPU and by the display buffer that was drawn into: the way before the frame ledger
// (ledger/), which decides with KYTY_FRAME_LEDGER=2. To be deleted with it, but for the display buffers.
//
// RECORD notes the draws into display buffers, MARK what the GPU has passed, VideoOut registers the buffers and asks at a flip. The lock is for which
// frames each buffer holds; the rest are atomics.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "graphics/picture/run/guides.h"

namespace Picture::Run {

class FlipPairing {
public:
	explicit FlipPairing(Guides& guides): guides_(guides) {}
	FlipPairing(const FlipPairing&)            = delete;
	FlipPairing& operator=(const FlipPairing&) = delete;

	// ---- VideoOut ----
	void AddBuffer(uint64_t address, uint64_t size); // as the title registers it
	// At a flip of the buffer at `buffer` (index `index`): the frame whose image it holds, else the one that FlipPassed has noted for that flip.
	// The image decides: the newest frame that drew the buffer, no later than the flip itself (its GPU-order tag). Titles that flip the previous frame's
	// buffer (the flip follows the next frame's TAA) get their own frame's guides, not the next one's; the tag alone is the fallback.
	uint64_t FrameOf(uint64_t buffer, int index);

	// ---- MARK ----
	void                   FramePassed(uint64_t frame); // in GPU order with the flips
	void                   FlipPassed(int index);
	[[nodiscard]] uint64_t Passed() const { return passed_.load(std::memory_order_acquire); } // the newest frame
	[[nodiscard]] uint64_t Flips() const { return flips_.load(std::memory_order_relaxed); } // of the game, so far. Any thread

	// ---- RECORD ----
	[[nodiscard]] bool Watching() const { return any_.load(std::memory_order_relaxed) && guides_.Images().Ready(); } // it wants to know of draws
	// A draw into colour target `target`: if that lies in a display buffer, the frame of the newest guides drew the buffer.
	struct Drawn {
		bool display = false; // it does
		bool noted   = false; // the first draw of that frame into it
	};
	Drawn    DrawInto(uint64_t target);
	uint32_t InDisplay(const uint64_t (&targets)[8]) const; // bit i: target i lies in a display buffer
	// (frame generation on the PSSR route, diagnostic) The first 8 distinct shaders that draw a full-screen triangle into a registered display buffer, with
	// the target's CB format: which final pass the HUD-less frame can come from (HudPicture::IsPass says whether the profile knows it).
	void LogDisplayPass(uint64_t shader, uint64_t target, uint32_t format);

private:
	static constexpr unsigned kBuffers = 16;
	struct Buffer { // in the order of registration, never taken out; `size` is written before `address` is published
		std::atomic<uint64_t> address {0}, size {0};
	};
	struct Holds { // the last frames drawn into one buffer, newest last
		uint64_t                address = 0;
		std::array<uint64_t, 4> frames {};
		unsigned                n = 0;
	};
	struct Counts {
		uint64_t flips = 0, same = 0, earlier = 0, later = 0, no_image = 0, no_tag = 0, stale = 0;
	};
	struct PassLog { // ends after 8 lines; at most 64 shaders looked at
		std::atomic<bool>     done {false};
		std::mutex            mutex; // for the two below
		std::vector<uint64_t> seen;
		unsigned              logged = 0;
	};

	[[nodiscard]] uint64_t BufferAt(uint64_t address) const; // the one it lies in; 0: none
	void                   Log(uint64_t buffer, int index, uint64_t tag, uint64_t image) const;

	Guides& guides_;

	std::atomic<uint64_t>                       passed_ {0}, flips_ {0};
	std::array<std::atomic<uint64_t>, kBuffers> at_flip_ {}; // by buffer index
	std::mutex                                  mutex_;      // for holds_ and counts_
	std::array<Holds, kBuffers>                 holds_ {};
	std::array<Buffer, kBuffers>                buffers_ {};
	std::atomic<bool>                           any_ {false};
	Counts                                      counts_;
	PassLog                                     pass_log_;
};

} // namespace Picture::Run
