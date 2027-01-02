#pragma once
#include "graphics/picture/framegen/xefg/settings.h"

#include <cstdint>

namespace Picture::FrameGen::Xefg {

[[nodiscard]] uint64_t EngineBytesFor(Size shown, Size guides);
[[nodiscard]] uint64_t BytesFor(const Settings& settings, Size frame, Size guides, bool without_hud);

} // namespace Picture::FrameGen::Xefg
