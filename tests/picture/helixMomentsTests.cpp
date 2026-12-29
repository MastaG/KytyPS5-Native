// The moments between two real frames at which HelixSR's library is asked for pictures (picture/framegen/helix/moments.h).
#include "graphics/picture/framegen/helix/moments.h"
#include "picture/check.h"

#include <cmath>

using Picture::FrameGen::Helix::kMostPictures;
using Picture::FrameGen::Helix::Moment;
using Picture::FrameGen::Helix::MomentNear;

// Even steps, as the dynamic cadence takes them where every real frame is shown: exactly those, and the first of them is a first picture.
PICTURE_TEST(HelixEvenSteps) {
	for (uint32_t steps = 2; steps <= kMostPictures + 1; steps++) {
		for (uint32_t i = 1; i < steps; i++) {
			const float  t = static_cast<float>(i) / static_cast<float>(steps);
			const Moment m = MomentNear(t);
			CHECK(m.count >= 1 && m.count <= kMostPictures && m.index >= 1 && m.index <= m.count && std::fabs(m.At() - t) < 1e-5f);
		}
		CHECK((MomentNear(1.0f / static_cast<float>(steps)) == Moment {steps - 1, 1}));
	}
	CHECK((MomentNear(0.5f) == Moment {1, 1} && MomentNear(2.0f / 3.0f) == Moment {2, 2}));
}
// Any other: never further off than half of the widest gap, and none where a real frame is nearer.
PICTURE_TEST(HelixNearestMoment) {
	for (int i = 0; i <= 1000; i++) {
		const float  t = static_cast<float>(i) / 1000.0f;
		const Moment m = MomentNear(t);
		const float  real = std::fmin(t, 1.0f - t), off = m == Moment {} ? real : std::fabs(m.At() - t);
		CHECK(off <= 1.0f / 12.0f + 1e-3f && off <= real + 1e-3f);
	}
	CHECK((MomentNear(0.0f) == Moment {} && MomentNear(0.05f) == Moment {} && MomentNear(0.97f) == Moment {} && MomentNear(1.0f) == Moment {}));
}
