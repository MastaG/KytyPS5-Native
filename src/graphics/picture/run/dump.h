// A diagnostic (KYTY_NATIVE_UPSCALER_DUMP_COUNT, _EVERY, _DIR): what the diagnostic modes' copies left in the linear buffer, as numbers and as files. The
// frame worker's thread alone; the buffer is copied there, and looked at on a thread of its own.
#pragma once

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

class Dumps {
public:
	Dumps(const Control::Diagnostics& wanted, const Upscaler& upscaler): wanted_(wanted), upscaler_(upscaler) {}

	void Some(const Adapters::CapturedFrame& s); // the images of every so many frames, until there were enough

private:
	void Image(const Adapters::CapturedFrame& s, unsigned which);

	const Control::Diagnostics& wanted_;
	const Upscaler&             upscaler_;
	unsigned                    dumped_ = 0;
	FirstFew                    told_no_buffer_ {1};
};

} // namespace Picture::Run
