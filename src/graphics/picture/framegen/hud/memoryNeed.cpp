#include "graphics/picture/framegen/hud/memoryNeed.h"

namespace Picture::FrameGen::Hud {

// 8 pixels above 1200 lines, so that a word's letters are one element at every size; twice as many while there would be more cells than a 4K picture has.
Grid GridFor(Size picture) {
	constexpr uint64_t kMostCells = 130'000;
	const auto         with       = [&](uint32_t cell) { return Grid {cell, {(picture.w + cell - 1) / cell, (picture.h + cell - 1) / cell}}; };
	Grid               grid       = with(picture.h > 1200 ? 8 : 4);
	while (uint64_t {grid.cells.w} * grid.cells.h > kMostCells && grid.cell < 16) grid = with(grid.cell * 2);
	return grid;
}

uint64_t BufferBytes(const Grid& grid) {
	return kListBytes + uint64_t {grid.cells.w} * grid.cells.h * 4 * 4;
}

uint64_t BytesFor(Size picture) {
	return BufferBytes(GridFor(picture)) + kCountBytes;
}

} // namespace Picture::FrameGen::Hud
