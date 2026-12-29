#include "graphics/picture/framegen/helix/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"
#include "graphics/picture/framegen/hud/memoryNeed.h"

namespace Picture::FrameGen::Helix {

// Measured without a game on 2026-12-29: 392 MiB for the library at 3840x2160, 249 at 2560x1440, 191 at 1920x1080. The program itself, with Wine, is a guess.
uint64_t BytesFor(Size frame, Size guides, bool hud_moves) {
	constexpr uint64_t kLibrary = 125ull << 20u, kLibraryAt4K = 267ull << 20u, kProgram = 120ull << 20u;
	const uint64_t     pixels = uint64_t {frame.w} * frame.h;
	return 3 * ImageBytes(frame, 4) + 2 * ImageBytes(guides, 4) + kLibrary + kLibraryAt4K * pixels / (3840ull * 2160ull) + kProgram + (hud_moves ? Hud::BytesFor(frame) : 0);
}

} // namespace Picture::FrameGen::Helix
