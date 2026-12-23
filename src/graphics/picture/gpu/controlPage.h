// The control buffer: Kyty's compute programs, the descriptor tables they read, and the flags and marks the GPU and the CPU exchange.
#pragma once
#include <cstdint>

namespace Picture::Gpu {

bool     CtlReady();
uint8_t* CtlCpu();
uint64_t CtlVa();
bool     EnsureControl(bool transparent_ui_alpha_one);

} // namespace Picture::Gpu
