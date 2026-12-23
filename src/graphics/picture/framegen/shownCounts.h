// How many real and generated pictures were shown, how evenly, and why the dynamic cadence made none: some lines every 5 seconds.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Picture::FrameGen {

struct DynamicCounts {
	uint64_t vblanks = 0, between = 0, wanted = 0; // those between two real frames; far enough from both for a generated one
	uint64_t apart[5] {};                          // of those between: how many vblanks the two frames are apart (4: or more)
	uint64_t pairs = 0, started_over = 0, refused = 0, no_guides = 0; // pairs the generator got
	uint64_t not_shown = 0;               // pictures generated only to fill a history
	uint64_t frames = 0, unknown = 0;     // real frames; without a number their guides are found by
};

// The real frames of fixed 2x that had a time of their own (RealFramePace).
struct PaceCounts {
	static constexpr double kLate = 0.001; // seconds past its time

	uint64_t on_time = 0, early = 0, late = 0; // early: the next flip came first
	double   latency = 0, lead = 0;            // RealFramePace's, as they are now
};

class ShownCounts {
public:
	DynamicCounts dynamic;
	PaceCounts    pace;

	// A picture is on its way to the screen, at this time: it was handed to the display or, where that is known, its work on the GPU was done, if
	// later. A gap of more than 250 ms, a pause or a load, is not counted.
	void At(double time);
	// The same picture at a fixed refresh rate: the refresh of the display that it went out for. So long the one before it was held; a generated picture
	// and the real frame after it are told together ("2/2").
	void Held(int64_t refresh, bool generated);
	// One was shown that frame generation has no part in: the next interval is nobody's.
	void Break() {
		last_    = 0;
		refresh_ = -1;
	}

	// One was shown. The text to log when it is time for it, else empty; what it says is counted anew.
	std::string Shown(bool generated, double now);

private:
	static constexpr size_t kIntervals = 2048; // more than 5 seconds of any display

	std::string DynamicLine() const;
	std::string EvenLine();
	std::string HeldText();

	bool     started_ = false;
	double   since_   = 0;
	uint64_t generated_ = 0, real_ = 0;

	double              last_ = 0;  // the last picture's time; 0: none
	std::vector<double> intervals_; // since the last line, in seconds

	static constexpr int                            kLongest = 9; // refreshes
	int64_t                                         refresh_ = -1; // the last picture's; -1: none
	bool                                            was_generated_ = false;
	int                                             before_ = 0; // how long the generated picture before the last real one was held; 0: there was none
	std::array<std::array<int, kLongest + 1>, kLongest + 1> held_ {}; // [generated, 0: alone][real, 0: a generated one alone]
};

} // namespace Picture::FrameGen
