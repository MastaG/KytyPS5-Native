// What HelixSR's frame generation takes of the memory, asked before it is started.
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen::Helix {

// `one_copy`: its program is told to keep each of its pictures once (Settings::one_copy).
uint64_t BytesFor(Size frame, Size guides, bool hud_moves, bool one_copy);

} // namespace Picture::FrameGen::Helix
