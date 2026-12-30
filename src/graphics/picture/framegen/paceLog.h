// KYTY_FRAMEGEN_PACE_LOG=<file> (diagnostic): one line per event of frame generation's pacing, whichever generator makes the pictures, "<kind> <value>", times in seconds of
// CLOCK_MONOTONIC, to line up with the kernel's vblank time stamps.
//  F <t>   a real frame taken for generation (fixed 2x, as all up to R)
//  G <t>   its generated frame presented (the call returned)
//  D <t>   the generated frame seen done on the GPU
//  W <ms>  the real frame's wait from D
//  (At a fixed refresh rate: F, D, and G and R when each picture was handed over.)
//  B <ms>  how long the GPU was at the game's work for this flip (fixed 2x that may hold the game)
//  L <ms>  the game's frames are held for so long from here on; 0: they are not (fixed 2x)
//  Q <t>   the present thread took the real frame (before the call)
//  R <t>   the real frame presented (the call returned), followed by 1 on time or 0 early
//  P <t>   without frame generation: a frame of the game's was handed over. The lines of every 5 seconds tell of these too then.
//  T <t>, C <vblanks> <kind>   the dynamic cadence, per vblank: its time, then the content time shown (0 a real frame, 1 a generated one, 2
//          nothing new). Even motion is C rising by 1 per vblank.
//  A <t> 0|1   from now on frame generation on the graphics queue waits for all that the presenter's own queue was given, or for the pictures it touches alone (KYTY_PRESENT_DETOUR_NEEDS)
//
// With KYTY_FKAT=1 (presentation/fkat.h) the file is there without the switch above, beside the title's log, and has these too, with or without frame generation, each with
// the time that it was written. ID stands for one picture that is put up:
//  N <t> ID real|made FRAME BEFORE PHASE SHOWN FLIP   a picture is drawn to be put up: FkatMark. FLIP: FkatMark::at_us, in seconds
//  V <t> ID                         it was handed to the display (the call returned); again when it was drawn once more
//  S <t> ID NUMBER taken            KytyLink takes it for the app, as its picture NUMBER (PictureFacts::frame)
//  S <t> ID 0 spare|left-out|nobody|no-image   it does not: the app shows fewer; the network is busy, or there is no memory; no app; the coder has all images
//  K <t> NUMBER BYTES READY WAITED CODED   it was coded and given to be sent. READY: when the GPU had drawn it, as far as it is known, WAITED, CODED: ms for the GPU and in the coder
//  X <t> NUMBER passed|replaced|crowded|network|failed|no-room|gone   it was taken, and does not go out: the coder was behind; its real frame never came to the display, or came sooner; the next one
//                                   took its place, because the title was uneven, or because the network was busy; it could not be coded; no memory; the app is gone, or gets
//                                   pictures of another size or kind now
//  H <t> RATE                       so many pictures in 1000 s does KytyLink say that the title makes
#pragma once
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>

namespace Picture::FrameGen {

class PaceLog { // any thread
public:
	static constexpr uint64_t kLines = 400000, kFkatLines = 2000000; // at most; the second with FKAT: an hour of 120 pictures a second
	static constexpr double   kFlushSec = 0.2; // so much of it at most is lost when the process ends without a word

	explicit PaceLog(std::string path, uint64_t most = kLines): most_(most), path_(std::move(path)) {} // empty: off
	~PaceLog();
	PaceLog(const PaceLog&)            = delete;
	PaceLog& operator=(const PaceLog&) = delete;

	// The file is made with the first line.
	void Line(char kind, double value);
	void Line(char kind, double value, int extra);
	// "<kind> <now> <the rest>"
	[[gnu::format(printf, 3, 4)]] void Words(char kind, const char* format, ...);
	// All that is written goes to the disk when the process ends by quick_exit, as a title does that is left, with the lines that still come until it is gone. For one log at most, which is never freed.
	void KeepToTheEnd();
	[[nodiscard]] bool Wanted() {
		std::lock_guard lock(mutex_);
		return file_ != nullptr || !path_.empty();
	}

private:
	bool Open();
	void Written(double now);
	void End();

	const uint64_t most_;
	std::mutex     mutex_; // for all below
	std::string path_;
	std::FILE*  file_  = nullptr;
	uint64_t    lines_ = 0;
	double      flushed_ = 0;     // when; seconds of CLOCK_MONOTONIC
	bool        ending_  = false; // each line is flushed
};

} // namespace Picture::FrameGen
