// A diagnostic (KYTY_NATIVE_UPSCALER_DUMP_COUNT, _EVERY, _DIR, _WHEN): the images of a few frames as numbers and as files. The diagnostic modes copy every frame into the
// linear buffer; beside an upscaler that buffer is there only when dumps are asked for, and only their frames are copied (adapters/testCopies.h). RECORD chooses the
// frames (DumpTurns); the rest is the frame worker's thread's: the buffer is copied there, and looked at on a thread of its own.
#pragma once

#include <cstdint>
#include <cstdio>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

// Which frames, and their number.
class DumpTurns {
public:
	explicit DumpTurns(const Control::Diagnostics& wanted): wanted_(wanted) {}
	int Take(uint64_t frame) { // -1: not this one
		if (!wanted_.dump_when.empty()) {
			if (std::remove(wanted_.dump_when.c_str()) == 0) { // a new round
				taken_ = 0;
				asked_ = true;
			}
			if (!asked_) return -1;
		}
		if (taken_ >= wanted_.dump_count || ((frame != 1 || asked_) && frame % wanted_.dump_every != 0)) return -1;
		return static_cast<int>(taken_++);
	}
	void TakeBack(int dump) { // that Take gave out last: the frame's commands are thrown away, and it comes again
		if (dump >= 0 && taken_ == static_cast<unsigned>(dump) + 1) taken_--;
	}

private:
	const Control::Diagnostics& wanted_;
	unsigned                    taken_ = 0;
	bool                        asked_ = false; // by the file dump_when
};

class Dumps {
public:
	Dumps(const Control::Diagnostics& wanted, const Upscaler& upscaler): wanted_(wanted), upscaler_(upscaler) {}

	void Of(const Adapters::CapturedFrame& s); // CapturedFrame::dump is set, and the GPU has made the copies

private:
	void Image(const Adapters::CapturedFrame& s, unsigned which);

	const Control::Diagnostics& wanted_;
	const Upscaler&             upscaler_;
	FirstFew                    told_no_buffer_ {1};
};

} // namespace Picture::Run
