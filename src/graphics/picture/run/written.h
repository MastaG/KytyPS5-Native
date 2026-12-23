// What one translation of a command buffer has done to the run (record.h, Translation), so that it can be taken back when these commands are thrown away.
//
// Kept while a buffer is translated: a few frames, and copies of small state from before the first change. Nothing is kept of what the next frame overwrites
// (counters of the log, the size that the game renders at).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/otherPass.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/upscale/sharedImages.h"

namespace Picture::Run {

struct Stray { // a job of the game's FSR 3 that belongs to no frame (Frames::strays_)
	uint64_t packet = 0, frame = 0; // the last frame when it was seen
};

struct Written {
	struct Taken {
		uint64_t                                 id = 0; // that the frame worker may have it by; 0: none (a TAA whose last pass comes later)
		std::shared_ptr<Adapters::CapturedFrame> before; // as it waited for its pass. Null: it was made here, of a packet or of a last pass
	};
	std::vector<Taken>                                    frames; // in their order
	std::vector<std::shared_ptr<Adapters::CapturedFrame>> runs;   // of a TAA, captured here

	std::vector<Stray>                                    strays; // that were met

	struct LastPass {
		Adapters::Composite::Handover::State handover;
		Adapters::Composite::OtherPass       other;
		uint64_t                             turn   = 0;     // of the handover, after the last change made here
		bool                                 shared = false; // another translation has changed it in between: it is left as it is
	};
	std::optional<LastPass>                           last_pass;
	std::optional<Adapters::Pssr::PacketRoute::State> packets;

	struct Mark {
		uint32_t before = 0, after = 0;
	};
	std::array<std::optional<Mark>, static_cast<size_t>(Upscale::Reader::Count)> marks;
};

// The translation under way on this thread, or none. It is made when there is something to write down: most buffers have nothing.
class WrittenNow {
public:
	WrittenNow() = default;
	explicit WrittenNow(std::shared_ptr<Written>* at): at_(at) {}
	explicit operator bool() const { return at_ != nullptr; }
	Written* operator->() const {
		if (*at_ == nullptr) *at_ = std::make_shared<Written>();
		return at_->get();
	}

private:
	std::shared_ptr<Written>* at_ = nullptr;
};

} // namespace Picture::Run
