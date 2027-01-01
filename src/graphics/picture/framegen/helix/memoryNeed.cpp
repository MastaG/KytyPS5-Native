#include "graphics/picture/framegen/helix/memoryNeed.h"

#include "graphics/picture/framegen/fidelityFxBytes.h"
#include "graphics/picture/framegen/hud/memoryNeed.h"

namespace Picture::FrameGen::Helix {
namespace {

struct Line {
	uint64_t fixed, at_4k; // MiB; the second grows with the pixels
};
// The program's own GPU buffers, without the pictures it shares with Kyty. Measured without a game on 2026-12-30 from the kernel's list of them, in MiB at 3840x2160,
// 2560x1440 and 1920x1080: 402, 296 and 265; with one copy 299, 247 and 233 (of half and full size the larger). It grows less than the pixels do: two lists of
// descriptors are 83 MiB at every size, and the driver's pools come in blocks of 16.
constexpr Line kUsual {220, 182}, kOneCopy {211, 88};
// The program's own pages and those of Wine's other processes: 91 to 104 MiB. Not counted: mapped files, 72 MiB, which the kernel can drop.
constexpr uint64_t kProcesses = 104;

} // namespace

uint64_t BytesFor(Size frame, Size guides, bool hud_moves, bool one_copy) {
	const Line&    line    = one_copy ? kOneCopy : kUsual;
	const uint64_t pixels  = uint64_t {frame.w} * frame.h;
	const uint64_t program = ((line.fixed + kProcesses) << 20u) + (line.at_4k << 20u) * pixels / (3840ull * 2160ull);
	return 3 * ImageBytes(frame, 4) + 2 * ImageBytes(guides, 4) + program + (hud_moves ? Hud::BytesFor(frame) : 0);
}

} // namespace Picture::FrameGen::Helix
