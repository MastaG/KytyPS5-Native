#include "graphics/picture/framegen/lsfg/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"

namespace Picture::FrameGen::Lsfg {

uint64_t SharedBytes(Size frame) {
	return 3 * ImageBytes(frame, 4);
}

uint64_t BytesFor(const Settings& settings, Size frame) {
	// From what MAKO's backend logs for a context (context_internal_bytes) at 4K with 16-bit floats (render-v5.8.0, 2026-12-29): 237 MB for the Performance
	// model at 0.5; without the three RGBA16F images of a frame's size that HDR10 takes, 37 and 114 MB for it at 0.5 and 1, 51 and 181 MB for Quality.
	// Whether a frame will be HDR is not known here: it is counted as if.
	constexpr double kFixed = 12e6, kHdr = 3 * 8;
	const double     pixels = static_cast<double>(frame.w) * frame.h;
	const double     flow   = static_cast<double>(settings.flow);
	return SharedBytes(frame) + static_cast<uint64_t>(kFixed + pixels * (kHdr + flow * flow * (settings.performance ? 12.5 : 21)));
}

} // namespace Picture::FrameGen::Lsfg
