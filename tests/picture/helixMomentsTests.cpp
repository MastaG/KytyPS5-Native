// The moments between two real frames at which HelixSR's library is asked for pictures (picture/framegen/helix/moments.h).
#include "graphics/picture/framegen/helix/moments.h"
#include "picture/check.h"

#include <cmath>
#include <vector>

using Picture::FrameGen::Helix::kHalfway;
using Picture::FrameGen::Helix::kMostPictures;
using Picture::FrameGen::Helix::Moment;
using Picture::FrameGen::Helix::MomentNear;
using Picture::FrameGen::Helix::Order;
using Picture::FrameGen::Helix::Pair;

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

// Whatever is asked for between two frames, in whatever order: a pair is opened once, first, and closed once, last.
PICTURE_TEST(HelixPairOpensAndCloses) {
	const auto check = [](const std::vector<float>& asked) {
		Pair pair;
		CHECK(pair.Rest() == Order {}); // (no frame yet)
		pair.Begin();
		std::vector<Moment> made;
		const auto          make = [&made](const Order& order) {
			if (order.before != 0) made.push_back({order.before, 1});
			if (order.moment != Moment {}) made.push_back(order.moment);
		};
		for (const float t: asked) make(pair.For(t));
		make(pair.Rest());
		CHECK(!made.empty() && made.front().index == 1 && made.back().index == made.back().count);
		for (size_t i = 0; i < made.size(); i++) CHECK((i == 0 || made[i].index != 1) && (i + 1 == made.size() || made[i].index != made[i].count));
		CHECK(pair.Rest() == Order {});
	};
	for (int a = 0; a <= 20; a++) {
		check({static_cast<float>(a) / 20});
		for (int b = 0; b <= 20; b++) check({static_cast<float>(a) / 20, static_cast<float>(b) / 20, 0.7f});
	}
	check({});
}
// The usual sequences cost no picture that nobody sees, and one that cannot be had is refused instead of made wrong.
PICTURE_TEST(HelixPairUsual) {
	for (uint32_t steps = 2; steps <= kMostPictures + 1; steps++) {
		Pair pair;
		pair.Begin();
		for (uint32_t i = 1; i < steps; i++) CHECK((pair.For(static_cast<float>(i) / static_cast<float>(steps)) == Order {0, {steps - 1, i}}));
		CHECK(pair.Rest() == Order {});
	}
	Pair pair;
	CHECK((pair.Begin(), pair.Rest() == Order {0, kHalfway}));
	CHECK((pair.Begin(), pair.For(0.5f) == Order {0, kHalfway} && pair.For(2.0f / 3) == Order {}));                              // closed
	CHECK((pair.Begin(), pair.For(2.0f / 3) == Order {2, {2, 2}} && pair.Rest() == Order {}));                                     // opened unseen
	CHECK((pair.Begin(), pair.For(1.0f / 3) == Order {0, {2, 1}} && pair.For(0.5f) == Order {0, {3, 2}} && pair.Rest() == Order {0, {2, 2}})); // closed unseen
}
