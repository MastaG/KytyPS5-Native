#include "graphics/picture/framegen/fsr3/motionCheckRules.h"
#include "picture/check.h"

#include <cstddef>

using namespace Picture::FrameGen::Fsr3;

PICTURE_TEST(Fsr3CheckNumbers) { // the order and the places the shader reads them at (fgMvCheck.comp, Pc)
	CHECK(offsetof(CheckNumbers, size) == 8 && offsetof(CheckNumbers, min_px) == 16 && offsetof(CheckNumbers, depth_tol) == 36);
	CHECK(offsetof(CheckNumbers, prev_valid) == 40 && offsetof(CheckNumbers, pass) == 44 && offsetof(CheckNumbers, refine_floor) == 48);
	CHECK(offsetof(CheckNumbers, refine_range) == 60 && offsetof(CheckNumbers, con_min) == 64 && offsetof(CheckNumbers, refine_max) == 76);
	CHECK(CheckGroups(1280) == 160 && CheckGroups(1281) == 161 && CheckGroups(1) == 1);
}

PICTURE_TEST(Fsr3FramePair) {
	FramePair p;
	CHECK(p.Current() == 0 && !p.Follows(1)); // frame 1 after nothing: an empty image is not frame 0
	p.Done(1);
	CHECK(p.Current() == 1 && p.Follows(2) && !p.Follows(3) && !p.Follows(1)); // a skipped frame, the same one again
	p.Done(2);
	CHECK(p.Current() == 0 && p.Follows(3) && !p.Follows(2)); // against the newest, not the one before it
	p.Forget();
	CHECK(p.Current() == 0 && !p.Follows(3));
	p.Done(3);
	CHECK(p.Follows(4));
}
