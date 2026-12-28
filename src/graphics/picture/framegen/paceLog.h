// KYTY_FRAMEGEN_PACE_LOG=<file> (diagnostic): one line per event of frame generation's pacing, whichever generator makes the pictures, "<kind> <value>", times in seconds of
// CLOCK_MONOTONIC, to line up with the kernel's vblank time stamps.
//  F <t>   a real frame taken for generation (fixed 2x, as all up to R)
//  G <t>   its generated frame presented (the call returned)
//  D <t>   the generated frame seen done on the GPU
//  W <ms>  the real frame's wait from D
//  (At a fixed refresh rate: F, D, and G and R when each picture was handed over.)
//  B <ms>  how long the GPU was at the game's work for this flip (fixed 2x that may hold the game)
//  Q <t>   the present thread took the real frame (before the call)
//  R <t>   the real frame presented (the call returned), followed by 1 on time or 0 early
//  P <t>   without frame generation: a frame of the game's was handed over. The lines of every 5 seconds tell of these too then.
//  T <t>, C <vblanks> <kind>   the dynamic cadence, per vblank: its time, then the content time shown (0 a real frame, 1 a generated one, 2
//          nothing new). Even motion is C rising by 1 per vblank.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace Picture::FrameGen {

class PaceLog {
public:
	static constexpr uint64_t kLines = 400000; // at most

	explicit PaceLog(std::string path): path_(std::move(path)) {} // empty: off
	~PaceLog();
	PaceLog(const PaceLog&)            = delete;
	PaceLog& operator=(const PaceLog&) = delete;

	// The file is made with the first line.
	void Line(char kind, double value);
	void Line(char kind, double value, int extra);
	[[nodiscard]] bool Wanted() const { return file_ != nullptr || !path_.empty(); }

private:
	bool Open();
	void Written();

	std::string path_;
	std::FILE*  file_  = nullptr;
	uint64_t    lines_ = 0;
};

} // namespace Picture::FrameGen
