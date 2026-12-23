// The search for a display buffer's writer (graphics/picture/ledger/writerSearch.h) in the running emulator, under KYTY_FRAME_LEDGER=1 or 2: what
// it reads guest memory and shaders with, and the calls of the scan and VideoOut. Nothing here changes what the GPU gets.
#pragma once
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/picture/ledger/writerSearch.h"

#include <cstdint>
#include <span>

namespace Picture {

// The memory instructions of a shader, and which descriptors they go through. A descriptor counts when the code loads it straight from user data,
// or through one pointer, and nothing else is seen to write those registers; the walk goes by address and not by branches.
ShaderStores StoresOf(std::span<const uint32_t> code);

WriterSearch& LedgerWriters(); // only behind LedgerOn()
// The scan of a ring's commands: whether to tell of each pass now.
inline bool LedgerWritersLook() { return LedgerOn() && !LedgerStampOn() && LedgerWriters().Looks(); }
// The thread that shows pictures, with the ledger's answer for a flip of the main output.
void LedgerWritersFlip(const FlipFrame& ledger);

} // namespace Picture
