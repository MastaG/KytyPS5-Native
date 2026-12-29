// What HelixSR's frame generation takes of the memory, asked before it is started.
#pragma once
#include "graphics/picture/base/base.h"

#include <cstdint>

namespace Picture::FrameGen::Helix {

uint64_t BytesFor(Size frame, Size guides);

} // namespace Picture::FrameGen::Helix
