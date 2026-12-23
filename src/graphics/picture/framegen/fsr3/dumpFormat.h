// A dump of the generator's frames: when one is due, and what it looks like on disk (read by experiments/auto-upscaler/fg_dump_view.py). No
// Vulkan and no files here (frameDump.h).
#pragma once
#include "graphics/picture/base/base.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::FrameGen::Fsr3 {

// When frames are dumped: `frames` ones in a row from each of these times on (seconds, ascending).
class DumpSchedule {
public:
	DumpSchedule(std::vector<double> times, int frames): times(std::move(times)), frames(frames) {}

	bool Due(double now); // a time missed by more than 30 s is left out
	bool Written();       // one more frame is on its way to disk; true: the last of its row

private:
	std::vector<double> times;
	int                 frames;
	size_t              next = 0;
	int                 left = 0; // of the running row
};

// One frame's pictures in its file, all of 4 bytes a pixel, each at a multiple of 256 bytes.
struct DumpLayout {
	enum Part { Real, Generated, Depth, Motion, WithoutHud, Parts };

	std::array<uint64_t, Parts> offset {}, bytes {}; // bytes 0: not there (WithoutHud only)
	uint64_t                    total = 0;

	uint64_t FileBytes() const; // up to the end of the last picture
};
DumpLayout LayoutOfDump(Size frame, Size guides, bool without_hud);

// What the file does not say about itself: one line of fg-dump.jsonl.
struct DumpNumbers {
	int      n = 0; // of the file (DumpFileName, ClaimDumpNumber)
	double   seconds = 0;
	Size     frame, guides, render;
	int      vk_format = 0;
	uint64_t boundary = 0, wanted_boundary = 0, frame_id = 0; // whose guides they are, whose the flip asked for, FidelityFX's number
	float    jitter[2] {}, mv_scale[2] {};
	uint32_t factor = 0;
	float    frame_ms = 0, near_plane = 0, far_plane = 0, fov_y = 0;
	bool     reset = false;
};
std::string DumpLine(const DumpNumbers& numbers, const DumpLayout& layout); // with its line end
std::string DumpFileName(int n);
inline constexpr const char* kDumpLinesFile = "fg-dump.jsonl";

} // namespace Picture::FrameGen::Fsr3
