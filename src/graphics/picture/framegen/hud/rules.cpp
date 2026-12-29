#include "graphics/picture/framegen/hud/rules.h"

#include <cstdio>

namespace Picture::FrameGen::Hud {

Constants ConstantsFor(Size picture, bool ten_bit, const Limits& limits, const Motion& motion) {
	const Grid grid = GridFor(picture);
	Constants  c;
	c.size[0]        = static_cast<int32_t>(picture.w);
	c.size[1]        = static_cast<int32_t>(picture.h);
	c.grid[0]        = static_cast<int32_t>(grid.cells.w);
	c.grid[1]        = static_cast<int32_t>(grid.cells.h);
	c.motion_size[0] = static_cast<int32_t>(motion.size.w);
	c.motion_size[1] = static_cast<int32_t>(motion.size.h);
	if (motion.size.w != 0 && motion.size.h != 0) {
		c.motion_way[0] = -motion.scale[0] * static_cast<float>(picture.w) / static_cast<float>(motion.size.w);
		c.motion_way[1] = -motion.scale[1] * static_cast<float>(picture.h) / static_cast<float>(motion.size.h);
	}
	c.motion     = static_cast<uint32_t>(motion.offset / 4);
	c.motion_row = motion.pitch;
	c.cell       = grid.cell;
	c.lo         = limits.lo;
	c.hi         = limits.hi;
	c.weigh      = static_cast<uint32_t>(limits.weigh);
	c.peak       = limits.peak;
	c.strong     = StrongOf(ten_bit);
	return c;
}

std::string Text(const Counts& now, const Counts& before) {
	char line[400];
	std::snprintf(line, sizeof(line),
	              "%u pairs of frames: %u elements stood still, %u went with the scene; left unmoved: %u without one like it, %u that could be several, %u at the "
	              "picture's edge, %u too large, %u see-through, %u too many; %u pairs left as they are, %u cells with a few HUD pixels alone",
	              now.pairs - before.pairs, now.still - before.still, now.moved - before.moved, now.unlike - before.unlike, now.alike - before.alike,
	              now.edge - before.edge, now.large - before.large, now.veil - before.veil, now.many - before.many, now.left - before.left, now.stray - before.stray);
	return line;
}

} // namespace Picture::FrameGen::Hud
