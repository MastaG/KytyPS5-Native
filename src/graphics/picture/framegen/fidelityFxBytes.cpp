#include "graphics/picture/framegen/fidelityFxBytes.h"

#include <algorithm>
#include <bit>

namespace Picture::FrameGen {

uint64_t ImageBytes(Size size, uint32_t pixel_bytes, bool mips) {
	constexpr uint64_t kBlockBytes = 0x10000;
	const auto         doublings   = static_cast<uint32_t>(std::countr_zero(pixel_bytes));
	const Size         block {256u >> (doublings / 2), 256u >> ((doublings + 1) / 2)};

	const auto blocks = [&](Size level) { return uint64_t {(level.w + block.w - 1) / block.w} * ((level.h + block.h - 1) / block.h); };
	uint64_t   sum    = blocks(size);
	while (mips && (size.w > 1 || size.h > 1)) {
		size = {std::max(size.w / 2, 1u), std::max(size.h / 2, 1u)};
		if (size.w <= block.w / 2 && size.h <= block.h / 2) { // this level and all below it share one block
			sum++;
			break;
		}
		sum += blocks(size);
	}
	return sum * kBlockBytes;
}

uint64_t OpticalFlowBytes(Size size) {
	constexpr int  kLevels = 7;
	constexpr Size kHistogram {256 * 9, 1};

	Size     grid  = {(size.w + 7) / 8, (size.h + 7) / 8}; // one vector for 8x8 pixels
	uint64_t bytes = ImageBytes(grid, 4);                  // the result; below, the last picture's and the one's before
	for (int level = 0; level < kLevels; level++) {
		bytes += 2 * ImageBytes({size.w >> level, size.h >> level}, 1) + 2 * ImageBytes(grid, 4);
		grid = {(grid.w + 1) / 2, (grid.h + 1) / 2};
	}
	return bytes + 2 * ImageBytes(kHistogram, 4) + 2 * ImageBytes({3, 1}, 4);
}

uint64_t InterpolationBytes(Size frame, Size guides) {
	const uint64_t shared = 3 * ImageBytes(guides, 4); // depth and motion, widened, and the depth before
	const uint64_t fields = 5 * ImageBytes(guides, 4) + ImageBytes(guides, 2); // depth, two kinds of motion in x and y; what comes into view
	const uint64_t whole  = ImageBytes(frame, 4) + ImageBytes(frame, 1) + ImageBytes({frame.w / 2, frame.h / 2}, 8, true); // the frame before, inpainting
	return shared + fields + whole + ImageBytes({1, 1}, 2) + 2 * 4096;                                                   // (and two small buffers)
}

uint64_t BackendBytes(uint32_t contexts) {
	constexpr uint64_t kOnce = 9871552, kEach = 921600;   // ffxGetScratchMemorySizeVK
	constexpr uint64_t kConstants = 4096ull * 50 * 4;      // one block for each pass of each frame on its way
	return kOnce + contexts * (kEach + kConstants);
}

} // namespace Picture::FrameGen
