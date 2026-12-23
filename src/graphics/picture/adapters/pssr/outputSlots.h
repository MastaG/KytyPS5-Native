// What the GPU still reads after a packet's frame is through the gate, or after a packet that was scaled plainly.
//
// Behind the gate the game's commands copy the upscaler's picture into the output, with tables of the frame's slot in the control buffer.
// Unlike the other ways, a packet's frame is followed by no pass of the game's that would show it has ended, so the translator marks the point
// (OutputComplete), and until the GPU has passed it the slot stays taken. For an upscaled frame Upscale::FrameWorker knows that (its late
// readers), because the upscaler may not be stopped either; here are the slots that plain scaling reads, and the exposures of the frames that
// were compressed for the upscaler.
#pragma once
#include <array>
#include <cstdint>

#include "graphics/picture/gpu/controlPage.h"

namespace Picture::Adapters::Pssr {

// Not synchronised: the frames' lock is held.
class OutputSlots {
public:
	[[nodiscard]] bool Free(uint64_t id) const { return scaled_[At(id)] == 0; }
	void               Scaled(uint64_t id) { scaled_[At(id)] = id; }
	void               Compressed(uint64_t id) { compressed_[At(id)] = id; } // the frame's exposure is in SetId::PssrExposure once it has run

	void               Withdraw(uint64_t id) { // its commands never went to the GPU
		if (scaled_[At(id)] == id) scaled_[At(id)] = 0;
		if (compressed_[At(id)] == id) compressed_[At(id)] = 0;
	}

	// The GPU has passed the end of frame `id`, or (`reached` false) it is not known to: the slot then stays taken until it has passed a later
	// frame. All of them are on the graphics ring, which runs its commands in order: by then those of `id` have run, or never will. True: the
	// upscaler must start a new history, because the end is not known or because the exposure has jumped since the last compressed frame.
	bool Passed(uint64_t id, bool reached, const Gpu::ControlPage& page);

	using Ids = std::array<uint64_t, Gpu::kSlots>; // by slot; 0: free
	[[nodiscard]] const Ids& ScaledIds() const { return scaled_; }

private:
	static size_t At(uint64_t id) { return id % Gpu::kSlots; }
	bool          ExposureJumped(uint64_t id, const Gpu::ControlPage& page);

	Ids                           scaled_ {}, compressed_ {};
	std::array<bool, Gpu::kSlots> given_up_ {}; // the end of what `scaled_` has there is not known
	float    last_exposure_ = 0; // of the last compressed frame that has passed
	uint64_t jumps_         = 0;
};

} // namespace Picture::Adapters::Pssr
