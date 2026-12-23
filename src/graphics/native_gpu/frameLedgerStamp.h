// KYTY_FRAME_LEDGER=stamp: the frame's number written into its picture and read back from the shown one (graphics/picture/ledger/stamp.h).
// Diagnostic: the blocks are in the picture. The commands and their place; the rest is in stamp.h.
//
// The way of a stamp: the front (nativeUpscaler.cpp) names the image a call makes, StampMade; the translator puts the words behind the last
// pass that writes that image and before anything reads it, StampWords, or forgets it where that image is not what the game composes from,
// StampDrop; VideoOut has the squares of the display buffer's copy read (Presenter::ReadSquares) and hands them on, StampRead.
#pragma once
#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/ledger/stamp.h"

#include <cstdint>
#include <vector>

namespace Picture {

StampCheck& FrameStamp(); // the running emulator's; only behind LedgerStampOn()

inline bool LedgerStamps() { return LedgerStampOn() && LedgerRecords(); }

// Before the first translated buffer: the open control buffer, with the program and its tables; it stays open. Null: there is none, and nothing
// is stamped.
void StampInstall(const Gpu::ControlPage* page);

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
inline void StampMade(const Adapters::CapturedFrame& frame) { // into its output
	const auto& output = frame.res[Adapters::kOutput];
	if (output.present) StampMade(output.t.fields, frame.n.output.w, frame.n.output.h);
}
// Something writes the output image of a PSSR packet (Pssr::PacketRoute): it may be a display buffer itself, and it is a picture for a stamp.
void StampOutputWritten(const uint32_t (&output)[8]);
inline void StampDrop() {
	if (LedgerStamps()) StampForget();
}

// The thread that shows pictures, or learns that the GPU has finished a readback.
void StampNames(uint64_t request, const Shown& shown);
void StampCopied(uint64_t request, StampCopy copy);
void StampRead(uint64_t request, const uint8_t* texels, StampForm form, uint32_t ways);

} // namespace Picture
