// KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick | smooth (default): which clock the dynamic cadence has, FSR 3's and MAKO FG's (framegen/dynamicCadence.h).
#pragma once

namespace Picture::Control {

[[nodiscard]] bool DynamicClockSmooth(); // read once, and said once if it is not the usual one
[[nodiscard]] bool DynamicClockSmoothFrom(const char* value);

} // namespace Picture::Control
