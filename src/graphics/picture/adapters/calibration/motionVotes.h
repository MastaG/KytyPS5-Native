// What a game's motion vectors mean, by trying: the convention that moves the frame before onto this one.
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

#include "graphics/picture/adapters/calibration/findings.h"
#include "graphics/picture/adapters/calibration/imageShift.h"

namespace Picture::Adapters::Calibration {

const std::vector<Convention>& Conventions(); // all that are tried: three units, both signs of each axis

// The mean error of the frame before, moved by each convention, over the pixels with detail that move; the last entry is that of not moving it.
// Empty: too few pixels move.
std::vector<double> MotionErrors(const FramePair&, Size render);

class MotionVotes {
public:
	MotionVotes();
	// A frame pair votes when its best convention is clearly better than no motion and than the second best.
	void                                    Add(const std::vector<double>& errors);
	[[nodiscard]] std::optional<Convention> Verdict() const; // four votes, three quarters of them for one
	[[nodiscard]] int                       Pairs() const { return pairs_; }
	[[nodiscard]] int                       Votes() const { return votes_; }

private:
	std::vector<int> wins_;
	int              pairs_ = 0, votes_ = 0; // pairs with enough motion; those of them that voted
};

} // namespace Picture::Adapters::Calibration
