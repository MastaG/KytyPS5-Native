// The compute shader registers that Kyty's dispatches write (emit.h), by their dword offset from 0x2c00. The translator sets exactly these
// back to the game's values after them: a register written but not listed here would keep Kyty's value in the game's next dispatch.
#pragma once
#include <cstdint>

namespace Picture::Gpu {

inline constexpr uint32_t kTouchedSh[] = {0x204u, 0x205u, 0x206u, 0x207u, 0x208u, 0x209u, 0x20Cu, 0x20Du, 0x212u,
                                          0x213u, 0x228u, 0x240u, 0x241u, 0x242u, 0x243u, 0x244u, 0x245u};

} // namespace Picture::Gpu
