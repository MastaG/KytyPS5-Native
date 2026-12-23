// Which slots of the control buffer the GPU may still read after a packet's frame is through the gate.
//
// Behind the gate the game's commands copy the upscaler's picture into the output, with tables of the frame's slot. Unlike the other ways,
// a packet's frame is followed by no pass of the game's that would show it has ended, so the translator marks the point (OutputComplete), and
// until the GPU has passed it the slot stays taken and the upscaler may not be stopped.
#pragma once
#include <array>
#include <cstdint>

#include "graphics/picture/gpu/controlPage.h"

namespace Picture::Adapters::Pssr {

// Not synchronised: the frames' lock is held (a stop of the upscaler asks under the same one).
class OutputSlots {
public:
	[[nodiscard]] bool Free(uint64_t id) const { return upscaled_[At(id)] == 0 && scaled_[At(id)] == 0; }
	void               Upscaled(uint64_t id, bool compressed); // the frame's copy reads the upscaler's output
	void               Scaled(uint64_t id) { scaled_[At(id)] = id; }
	[[nodiscard]] bool UpscalerRead() const; // some frame's copy does

	// The GPU has passed the end of frame `id`, or (`reached` false) it is not known to: the slot then stays taken for good. True: the
	// upscaler must start a new history, because of that or because the exposure has jumped since the last compressed frame.
	bool Passed(uint64_t id, bool reached, const Gpu::ControlPage& page);

	using Ids = std::array<uint64_t, Gpu::kSlots>; // by slot; 0: free
	[[nodiscard]] const Ids& UpscaledIds() const { return upscaled_; }
	[[nodiscard]] const Ids& ScaledIds() const { return scaled_; }

private:
	static size_t At(uint64_t id) { return id % Gpu::kSlots; }
	bool          ExposureJumped(uint64_t id, const Gpu::ControlPage& page);

	Ids                           upscaled_ {}, scaled_ {};
	std::array<bool, Gpu::kSlots> compressed_ {}; // the frame's exposure is in SetId::PssrExposure
	float                         last_exposure_ = 0; // of the last compressed frame that has passed
	uint64_t                      jumps_         = 0;
};

} // namespace Picture::Adapters::Pssr
