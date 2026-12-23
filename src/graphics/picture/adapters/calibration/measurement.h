// Finds out what findings.h names, in the first seconds of play, while the game's own TAA still runs: each of its runs gives its constants,
// and, a few frames later, its images. The verdict comes when every question has a clear answer.
//
//   Jitter    two constants that cycle; or, when the TAA reads none, the two whose change the picture follows.
//   Exposure  the constant that is the ratio of the output's brightness to the input's.
//   Motion    the convention in which the vectors move the last frame onto this one.
//   Depth     reversed or not, by where most of its values lie.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "graphics/picture/adapters/calibration/constants.h"
#include "graphics/picture/adapters/calibration/exposure.h"
#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/calibration/imageShift.h"
#include "graphics/picture/adapters/calibration/jitter.h"
#include "graphics/picture/adapters/calibration/motionVotes.h"
#include "graphics/picture/adapters/calibration/pictureSample.h"

namespace Picture::Adapters::Calibration {

class Measurement {
public:
	struct Rules {
		std::vector<Block> blocks; // what the TAA reads
		bool               jitter_from_image = false;
	};
	explicit Measurement(Rules rules): rules_(std::move(rules)) {}

	// The two halves of a frame. Its constants (nothing: they could not be read), from a thread that must not wait: they are only put down.
	// Later its picture, from one other thread, which does all the work here. That call may give the verdict; nothing is to be asked after that.
	void                    AddConstants(uint64_t frame, Size render, std::optional<Constants> constants);
	std::optional<Findings> AddPicture(PictureSample sample);

	struct Counts {
		size_t constants = 0, shifts = 0; // frames
	};
	[[nodiscard]] Counts Seen() const; // by the last picture, on its thread

private:
	struct Arrived { // the arguments of AddConstants
		uint64_t                 frame = 0;
		Size                     render;
		std::optional<Constants> constants;
	};
	void                                   TakeArrived();
	void                                   MeasureShift(const PictureSample&);
	std::optional<JitterFit>               JitterByPicture();
	void                                   FitShifts();
	std::optional<Findings>                Verdict();
	void                                   LogFits(size_t usable) const;
	[[nodiscard]] bool                     IsNext(const PictureSample&) const;
	[[nodiscard]] std::optional<Shift>     ShiftBetween(uint64_t before, uint64_t after) const;
	[[nodiscard]] std::optional<JitterFit> ClearFit() const;

	const Rules         rules_;
	std::mutex          mutex_; // over the next one alone
	std::deque<Arrived> arrived_; // since the last picture, the newest kKept

	// The thread's that adds the pictures. By frame, the newest kKept.
	std::map<uint64_t, Constants> constants_;
	std::map<uint64_t, double>    ratios_; // output brightness by input brightness
	std::map<uint64_t, Shift>     shifts_; // from the frame before
	Size                          render_;
	uint64_t                      pictures_ = 0, unread_ = 0, dark_ = 0; // samples; constants not read; pictures without a ratio

	std::vector<float>     last_input_; // the last picture's
	uint64_t               last_frame_ = 0;
	MotionVotes            motion_;
	std::optional<bool>    depth_inverted_;
	std::vector<JitterFit> fits_; // at the last look
	// How many looks in a row found the same pair of constants.
	std::optional<JitterFit> steady_;
	int                      steady_looks_ = 0;
};

} // namespace Picture::Adapters::Calibration
