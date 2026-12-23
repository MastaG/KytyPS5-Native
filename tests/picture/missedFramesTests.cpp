#include "graphics/picture/adapters/missedFrames.h"
#include "picture/check.h"

using namespace Picture;
using namespace Picture::Adapters;

namespace {
constexpr Size kRender {2560, 1440}, kOutput {3840, 2160}, kSmall {640, 360};
}

PICTURE_TEST(MissedFramesBeginAHistory) {
	MissedFrames m;
	CHECK(!m.Taken(kRender, kOutput) && !m.Taken(kRender, kOutput));
	m.Missed(kRender, {}); // its images could not be read
	CHECK(m.Taken(kRender, kOutput) && !m.Taken(kRender, kOutput)); // once
	m.Missed({}, {}); // not even its size
	CHECK(m.Taken(kRender, kOutput));
	m.Missed(kRender, {4096, 2160}); // the output has grown: it did not fit
	m.Missed({3840, 2160}, kOutput); // or the game's dynamic resolution has
	CHECK(m.Taken(kRender, kOutput));
	m.Missed(kSmall, kSmall); // the shader runs for another image
	m.Missed(kSmall, {});
	CHECK(!m.Taken(kRender, kOutput));
}

// The shader runs in each frame for another image of the same size too: that would be a history of one frame, for ever.
PICTURE_TEST(MissedFramesThatComeEachTime) {
	MissedFrames m;
	int          resets = 0;
	for (int i = 0; i < 100; i++) {
		m.Missed(kRender, {});
		resets += m.Taken(kRender, kOutput) ? 1 : 0;
	}
	CHECK(resets == static_cast<int>(BelievedGap::kEachTime));
	CHECK(!m.Taken(kRender, kOutput)); // a frame without one between: from here on they count again
	m.Missed(kRender, {});
	CHECK(m.Taken(kRender, kOutput));
}
