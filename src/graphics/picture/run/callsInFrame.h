// The calls of an upscaler that works in the game's own frame (upscale/inFrame.h): from its answer to a packet until the GPU is through its commands, or never sees
// them.
//
// The frames' lock is held for all of it. Only the upscaler itself is asked for its commands outside of that lock (Frames::TakePacket): the lock is wanted by
// threads that must not wait for it. RECORD is the only thread that asks.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/call.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/upscale/inFrame.h"

namespace Picture::Run {

class CallsInFrame {
public:
	explicit CallsInFrame(Upscaler& upscaler): upscaler_(upscaler) {}

	// ---- RECORD ----
	// At the next packet: what the translator has made of the last call. One that it refused counts as a refused picture.
	void LastAnswered();
	// A picture that the upscaler does not take, for this reason. After eight in a row a running one stops.
	void Refused(const std::string& why);
	// The upscaler's answer for frame `frame`, `ms` after it was asked. None: `call` is for the translator.
	Adapters::Pssr::Reason Take(const Upscale::Recorded& recorded, uint64_t frame, Size render, double ms, std::shared_ptr<Gpu::Call>* call);
	// The commands of this frame were thrown away; the same buffer may be translated again (takeBack.cpp). And: it is not any more.
	void TakenBack(uint64_t frame);
	void BufferEnds();

	// ---- MARK ----
	// The GPU has passed the end of the frame, whoever has upscaled it, or (`reached` false) it is not known to: then what the frame has stays until a later one has
	// passed. All of them are on the graphics ring, which runs its commands in order.
	void Passed(uint64_t frame, bool reached);

private:
	void Count(double ms);

	Upscaler& upscaler_;

	std::shared_ptr<Gpu::Call> last_; // the translator has not been asked about it
	uint64_t                   last_frame_ = 0;
	uint32_t                   last_run_   = 0; // Upscale::Machine::generation
	Size                       last_render_, last_makes_;
	std::vector<uint64_t>      withdrawn_; // thrown away, and not made again yet
	std::vector<uint64_t>      given_up_;  // their end is not known. As many as there are slots at most (Pssr::OutputSlots)
	Upscale::RefusedInARow     in_a_row_;

	uint32_t told_run_ = 0; // the last run that has a line about its first picture
	FirstFew tell_refused_ {16};
	struct { // since the last line
		uint32_t calls = 0;
		double   sum = 0, longest = 0;
	} times_;
};

} // namespace Picture::Run
