#include "graphics/picture/framegen/xefg/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"
#include "graphics/picture/framegen/hud/memoryNeed.h"

namespace Picture::FrameGen::Xefg {

uint64_t EngineBytesFor(Size shown, Size guides) {
	constexpr uint64_t kFixed = 10u << 20u, kAPixel = 61, kAGuide = 2;
	return kFixed + uint64_t {shown.w} * shown.h * kAPixel + uint64_t {guides.w} * guides.h * kAGuide;
}

uint64_t BytesFor(const Settings& settings, Size frame, Size guides, bool without_hud) {
	const Size shown = ShownSize(frame, settings.screen);
	const bool hud   = settings.hud.on && without_hud;
	uint64_t   bytes = EngineBytesFor(shown, guides) + 4 * ImageBytes(guides, 4) + (hud ? 3 : 2) * ImageBytes(shown, 4);
	if (hud && shown != frame) bytes += ImageBytes(frame, 4);
	if (hud && settings.hud_moves) bytes += Hud::BytesFor(shown);
	return bytes;
}

} // namespace Picture::FrameGen::Xefg
