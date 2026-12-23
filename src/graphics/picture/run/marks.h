// What the shadow translator's label tracker tells a game's run, in the order of the GPU's end marks (MARK). None of it waits.
#pragma once

#include <cstdint>

namespace Picture::Run {

// The boundary's end mark has passed (`reached`), or was abandoned (drain/stop).
void GpuComplete(uint64_t id, bool reached);
// At Boundary::retire_id's point; `reached` false: it was given up, and the GPU may never have got there.
void OutputComplete(uint64_t id, bool reached);
// KYTY_HLX_EARLY_START (with KYTY_HLX_PRERECORD; dmorazasanchez's): whether the shadow notes which CS holds each boundary
// (EarlyStartWanted), whether a boundary is gated (its rest held for HLX), and the fence of the CS that holds boundary
// `id` as a sync_file, or -1 (BoundarySubmitted takes the fd in either case).
bool EarlyStartWanted();
bool BoundaryGated(uint64_t id);
void BoundarySubmitted(uint64_t id, int fence_fd);
// At a flip of display buffer `index`: the last boundary before it is that flip's frame's (the title may already be a frame further on the GPU when the
// presenter shows the flip).
void FgNoteFlip(int index);

} // namespace Picture::Run
