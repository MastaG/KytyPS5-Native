#include "graphics/picture/framegen/fsr3/heldGuides.h"
#include "picture/check.h"

#include <vector>

using Picture::FrameGen::Fsr3::HeldGuides;

namespace {
std::vector<int> g_released;
}

PICTURE_TEST(Fsr3HeldGuides) {
	g_released.clear();
	HeldGuides h([](int set) { g_released.push_back(set); });
	h.Submitted(1); // nothing recorded
	h.Retire([](uint64_t) { return true; });
	CHECK(g_released.empty());
	h.Recorded(4);
	h.Retire([](uint64_t) { return true; });
	CHECK(g_released.empty()); // recorded, not submitted: the GPU has yet to read it
	h.Submitted(10);
	h.Submitted(11); // the same set is not held twice
	h.Recorded(5);
	h.Submitted(12);
	h.Recorded(0);
	h.Retire([](uint64_t tick) { return tick <= 11; });
	CHECK(g_released == std::vector<int> {4});
	h.ReleaseAll(); // set 0 is a set as well
	CHECK(g_released == (std::vector<int> {4, 5, 0}));
	h.ReleaseAll();
	CHECK(g_released.size() == 3);
}
