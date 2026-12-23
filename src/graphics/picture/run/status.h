// What the player is told: the menu's line, and the rows that do not run as asked.
#pragma once

#include <optional>

#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

void Report(const char* row, const std::optional<Control::Shortfall>& s); // (a row that does not run as asked; nothing: it does)

} // namespace NativeUpscaler
