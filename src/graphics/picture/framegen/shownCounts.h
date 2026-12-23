// How many real and generated pictures were shown, and why the dynamic cadence made none: a line every 5 seconds.
#pragma once
#include <cstdint>
#include <string>

namespace Picture::FrameGen {

struct DynamicCounts {
	uint64_t vblanks = 0, between = 0, wanted = 0; // those between two real frames; far enough from both for a generated one
	uint64_t apart[5] {};                          // of those between: how many vblanks the two frames are apart (4: or more)
	uint64_t pairs = 0, started_over = 0, refused = 0, no_guides = 0; // pairs the generator got
	uint64_t not_shown = 0;               // pictures generated only to fill a history
	uint64_t frames = 0, unknown = 0;     // real frames; without a number their guides are found by
};

class ShownCounts {
public:
	DynamicCounts dynamic;

	// One was shown. The text to log when it is time for it, else empty; what it says is counted anew.
	std::string Shown(bool generated, double now);

private:
	std::string DynamicLine() const;

	bool     started_ = false;
	double   since_   = 0;
	uint64_t generated_ = 0, real_ = 0;
};

} // namespace Picture::FrameGen
