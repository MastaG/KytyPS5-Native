#include "graphics/picture/framegen/mako/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"
#include "graphics/picture/framegen/hud/memoryNeed.h"
#include "graphics/picture/framegen/mako/motion.h"

namespace Picture::FrameGen::Mako {

uint64_t RuntimeBytesFor(const RuntimeSettings& settings, Size frame, Size guides, bool without_hud) {
	const uint64_t history = (settings.hud.on && without_hud ? 3 : 2) * ImageBytes(frame, 4);
	uint64_t       bytes   = history + MaskBytes(frame) + TensorWords(guides) * 4 + 4096; // (the last: its weights, its camera-motion block)
	if (settings.hud.on && settings.hud_moves && without_hud) bytes += Hud::BytesFor(frame);
	if (settings.optical_flow) {
		const Size measured = MeasuredSize(frame), grid = VectorGrid(measured);
		bytes += uint64_t {grid.w} * grid.h * 4; // behind the tensor
		bytes += ImageBytes(measured, 4) + OpticalFlowBytes(measured) + BackendBytes(1);
	}
	return bytes;
}

uint64_t ProgramBytesFor(Size frame) {
	constexpr uint64_t kProgram = 356'000'000;
	return 3 * ImageBytes(frame, 4) + kProgram;
}

uint64_t ProgramAgainBytesFor(Size frame) {
	constexpr uint64_t kProgram = 210'000'000;
	return 3 * ImageBytes(frame, 4) + kProgram;
}

} // namespace Picture::FrameGen::Mako
