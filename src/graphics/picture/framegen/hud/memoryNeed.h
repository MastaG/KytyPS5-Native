// What the HUD elements that go with the scene (step.h) take of the memory, and the cells a picture is divided into, on which that depends. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen::Hud {

constexpr uint32_t kElements = 512; // looked at in a picture. One with more is left as it is
constexpr uint32_t kMoving   = 32;  // of them at most

struct Grid {
	uint32_t cell = 0; // pixels a side
	Size     cells {};
};
Grid GridFor(Size picture);

// The one buffer: the lists, whose size is fixed, then four words a cell; and the small one that the counts come back in.
constexpr uint64_t kListBytes = 160 + 224 + uint64_t {kElements} * (2 * 64 + 32), kCountBytes = 64;
uint64_t           BufferBytes(const Grid& grid);
uint64_t           BytesFor(Size picture); // all of it

} // namespace Picture::FrameGen::Hud
