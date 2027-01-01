// Where the title's graphics work of a frame is cut, so that a job of somebody else's gets a turn on the ring between two parts of it. The kernel picks the
// next job by its context's priority, but only when one ends, and it hands the ring two at a time: a title whose frame is one job of 24 ms keeps
// frame generation's pictures waiting for 24 or 48 ms.
#pragma once
#include <cstdint>
#include <utility>

namespace Libs::Graphics::NativeGpu {

// One thread's. The title's work has edges where it can be cut; how many a frame has is learned from the frames before. The title's work is taken ahead of its
// flips, and these can come in clumps: so it is a mean, and a frame begins anywhere in the work.
class GpuTurns {
public:
	// Called at every edge; `flips`: the title's flips so far; `work`: how much lies between this edge and the one before, in any unit (1: every edge counts the
	// same). True: cut here, for about `parts` parts a frame, of as much work each. Below 2 parts, or before the first frame is over: never.
	bool Edge(uint32_t parts, uint32_t flips, uint32_t work = 1) {
		if (const uint32_t n = flips - std::exchange(flips_, flips); n != 0) {
			const float a_frame = static_cast<float>(work_) / static_cast<float>(n);
			if (known_ == Known::Frame) mean_ = mean_ == 0 ? a_frame : mean_ + (a_frame - mean_) / 8;
			known_ = known_ == Known::Nothing ? Known::Flip : Known::Frame; // (it began in the middle of a frame: what was up to the first flip is not a whole one)
			work_ = 0;
		}
		work_ += work;
		since_ += work;
		if (parts < 2 || mean_ == 0 || static_cast<float>(since_) < mean_ / static_cast<float>(parts)) return false;
		since_ = 0;
		return true;
	}

private:
	enum class Known : uint8_t { Nothing, Flip, Frame };

	Known    known_ = Known::Nothing;
	uint32_t work_ = 0, since_ = 0; // since the last flip; since the last cut
	uint32_t flips_ = 0;
	float    mean_  = 0;     // work a frame
};

// Into how many jobs the title's frame goes. `asked`: KYTY_FRAMEGEN_GPU_TURNS, below 0 unset. `apart`: no picture waits for the frame (ShadowPresentsApart).
constexpr uint32_t TurnsFor(int asked, bool frame_generation, bool apart) {
	if (!frame_generation) return 0;
	return asked >= 0 ? static_cast<uint32_t>(asked < 64 ? asked : 64) : apart ? 0u : 16u;
}

// How a job ends behind the part that was just queued.
enum class JobEnd : uint8_t {
	No,     // not here
	Stream, // the open stream ends with it: it goes out now
	Piece,  // its last piece takes the note along, for whoever puts it out: it waits in the queue, behind a piece held on the CPU or being one
};
// `behind_held`: a job may end at a piece that waits (KYTY_FRAMEGEN_GPU_TURNS_HELD). Without it a held piece changes nothing, as before there was a note.
constexpr JobEnd WhereJobEnds(bool behind_held, bool any_held, bool stream_open) {
	if (behind_held && any_held) return JobEnd::Piece;
	return stream_open ? JobEnd::Stream : JobEnd::No;
}

} // namespace Libs::Graphics::NativeGpu
