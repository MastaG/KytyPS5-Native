// The frames that have been given their commands and are not through yet: owed to the frame worker (upscale/frameWorker.h) until the GPU has passed them,
// and what that worker asks and tells of them.
//
// RECORD hands a frame over, with the frames' lock held; everything else here runs on the worker's thread, which holds no lock then. The worker has locks of
// its own. It takes the frames' lock once a turn, through `images_use`: a stop has to see every frame that was let in.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/dump.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/session.h"

namespace Picture::Run {

class InFlight {
public:
	// `images_use`: Worker().ImagesUse(), asked under the lock under which a frame is let in and owed.
	InFlight(const Title& title, const Choices& choices, Upscaler& upscaler, Guides& guides, const OwnPage& page, const Emulator& emulator,
	         std::function<Upscale::ImageUse()> images_use);
	InFlight(const InFlight&)            = delete;
	InFlight& operator=(const InFlight&) = delete;

	// The end of this frame's commands is to be waited for, and with a gate its picture.
	void                                      Owe(const std::shared_ptr<const Adapters::CapturedFrame>& s);
	Upscale::FrameWorker&                     Worker() { return worker_; }
	[[nodiscard]] const Upscale::FrameWorker& Worker() const { return worker_; }
	static const Adapters::CapturedFrame&     Captured(const Upscale::OwedFrame& f); // what was handed over

private:
	// The worker's hooks
	void                       BetweenFrames();
	[[nodiscard]] Upscale::Way WayOfFrame() const;
	void                       Complete(Upscale::FrameNumbers& n);
	void                       InputsDone(const Upscale::OwedFrame& f, bool reached);
	void                       Withdrawn(const Upscale::OwedFrame& f);
	void                       Served(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a);

	void LogFrame(const Adapters::CapturedFrame& s, uint8_t reset) const;
	void MeasureStall(uint64_t now, float upscaler_ms);

	const Title&                             title_;
	const Choices&                           choices_;
	Upscaler&                                upscaler_;
	Guides&                                  guides_;
	const OwnPage&                           page_;
	const std::function<Upscale::ImageUse()> images_use_;

	Upscale::FrameWorker worker_;

	// The worker's own.
	Dumps dumps_;
	struct Stall { // KYTY_NATIVE_UPSCALER_STALL: ms, since the last line
		double   sum = 0, longest = 0;
		unsigned n = 0;
	};
	Stall stall_;
};

} // namespace Picture::Run
