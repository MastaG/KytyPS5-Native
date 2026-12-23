// KYTY_FRAME_LEDGER=stamp: the frame's number written into its picture and read back from the shown one (graphics/picture/ledger/stamp.h).
// Diagnostic: the blocks are in the picture. The commands, their place and the program's memory; the rest is in stamp.h.
//
// The way of a stamp: the front (nativeUpscaler.cpp) names the image a call makes, StampMade; the translator puts the words behind the last
// pass that writes that image and before anything reads it, StampWords, or forgets it where that image is not what the game composes from,
// StampDrop; VideoOut has the squares of the display buffer's copy read (Presenter::ReadSquares) and hands them on, StampRead.
#pragma once
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/picture/ledger/stamp.h"

#include <cstdint>
#include <vector>

namespace Picture {

StampCheck& FrameStamp(); // the running emulator's; only behind LedgerStampOn()

inline bool LedgerStamps() { return LedgerStampOn() && LedgerRecords(); }

// Before the first translated buffer: the memory for the program and its tables, seen by the CPU at `cpu` and by the GPU at `va`, uncached;
// null: there is none, and nothing is stamped. It is never given back.
inline constexpr uint64_t kStampMemory = 0x2000;
void                      StampInstall(uint8_t* cpu, uint64_t va);

// RECORD. `texture`: the T# the picture is written through; w, h: the part of it the game uses, 0: all.
void StampMadeOf(const uint32_t* texture, uint32_t w, uint32_t h);
void StampForget();
bool StampWaits(); // an image is named and can be stamped
// The dispatch for it, for the graphics ring: the caller puts a wait for the shaders and a cache barrier before and after, and the compute
// registers it writes back (NativeUpscaler::kTouchedSh). False: nothing to write.
bool StampWords(std::vector<uint32_t>& ib);

inline void StampMade(const uint32_t* texture, uint32_t w = 0, uint32_t h = 0) {
	if (LedgerStamps()) StampMadeOf(texture, w, h);
}
inline void StampDrop() {
	if (LedgerStamps()) StampForget();
}

// The thread that shows pictures, or learns that the GPU has finished a readback.
void StampNames(uint64_t request, const Shown& shown);
void StampCopied(uint64_t request, StampCopy copy);
void StampRead(uint64_t request, const uint8_t* texels, StampForm form, uint32_t ways);

} // namespace Picture
