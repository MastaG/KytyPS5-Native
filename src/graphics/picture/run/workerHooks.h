// A frame on its way through the frame worker (upscale/frameWorker.h): owed by the translator, and what the worker's thread asks and tells of it.
#pragma once

#include <memory>

#include "graphics/picture/run/state.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperLink.h"

namespace NativeUpscaler {

const Snapshot& CapturedOf(const Upscale::OwedFrame& f);
void OweFrame(const std::shared_ptr<Snapshot>& s);
void BetweenFrames();
Upscale::Way WayOfFrame();
void CompleteNumbers(Upscale::FrameNumbers& n);
void FrameInputsDone(const Upscale::OwedFrame& f, bool reached);
void FrameServed(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a);

} // namespace NativeUpscaler
