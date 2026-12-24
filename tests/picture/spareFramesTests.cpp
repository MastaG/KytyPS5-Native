#include "graphics/picture/framegen/spareFrames.h"
#include "picture/check.h"

using Picture::FrameGen::SpareFrames;

PICTURE_TEST(SpareFramesGoWithTheGenerator) {
	SpareFrames s;
	CHECK(!s.OneGoes(5));
	s.Began(3);
	CHECK(!s.OneGoes(5)); // it needs them
	s.Ended();
	CHECK(s.OneGoes(5) && s.OneGoes(5) && s.OneGoes(4)); // (a frame the GPU still has goes at a later question)
	CHECK(!s.OneGoes(3) && !s.OneGoes(4)); // the game wants another one itself: it is not taken away at each frame
}

PICTURE_TEST(SpareFramesOfTwoRuns) {
	SpareFrames s;
	s.Began(3);
	s.Ended();
	CHECK(s.OneGoes(5));
	s.Began(5); // before they had all gone
	s.Ended();
	CHECK(s.OneGoes(4) && !s.OneGoes(3));
	SpareFrames early;
	early.Began(0); // before the game's first frame
	early.Ended();
	CHECK(early.OneGoes(2) && !early.OneGoes(1));
}
