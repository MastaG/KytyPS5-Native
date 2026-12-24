// Reads a PS5 shader's code for what it stores (graphics/picture/ledger/shaderStores.h), at dispatch time and without a compiler.
#pragma once
#include "graphics/picture/ledger/shaderStores.h"

#include <cstdint>
#include <span>

namespace Picture {

// `code`: from the shader's first dword, as much as can be read. A descriptor's origin is known when each of its words comes, by loads from user
// data and one pointer, and by copies between scalar registers, from one place. The walk goes by address over the code that can be reached, not
// along the branches: a register set differently on two ways has the value of the later code. (Compared with tools/upscaler-scan/isa_paths.py,
// which does the same with a disassembler, over the shaders of seven titles.)
ShaderStores StoresOf(std::span<const uint32_t> code);

} // namespace Picture
