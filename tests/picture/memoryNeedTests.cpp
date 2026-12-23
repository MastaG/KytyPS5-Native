// How much frame generation takes: against what was measured at 4K, and that it follows the sizes.
#include "graphics/picture/framegen/guideLayout.h"
#include "graphics/picture/framegen/memoryNeed.h"
#include "picture/check.h"

#include <initializer_list>

using namespace Picture;
using namespace Picture::FrameGen;

namespace {
constexpr Size k4K {3840, 2160}, k1080p {1920, 1080};
long Guides(uint32_t planes, Size without_hud) {
	return static_cast<long>(LayOutGuides({.render = k4K, .lines = 720, .sets = 6, .planes = planes, .without_hud = without_hud}).total >> 20u);
}
GeneratorAsk Ask(Maker maker, Size output, bool without_hud) {
	return {.choice = {maker}, .output = output, .guides = {1282, 720}, .without_hud = without_hud};
}
bool Within(long v, long from, long to) {
	return v >= from && v <= to;
}
} // namespace

PICTURE_TEST(GeneratorMemoryAsMeasured) {
	CHECK(GeneratorMiB({}) == 0);
	// FSR 3 without a picture without HUD: 175 MiB, and one frame more in the pool.
	CHECK(Within(GeneratorMiB(Ask(Maker::Fsr3, k4K, false)), 175 + 31, 175 + 34));
	// G35, everything together: FSR 3 took 470 to 580 MiB, MAKO FG in Kyty's runtime 270 on the PSSR route (no pictures without HUD) and 490.
	CHECK(Within(GeneratorMiB(Ask(Maker::Fsr3, k4K, true)) + Guides(4, k4K), 470, 580));
	CHECK(Within(GeneratorMiB(Ask(Maker::Mako, k4K, false)) + Guides(4, {}), 260, 280));
	CHECK(Within(GeneratorMiB(Ask(Maker::Mako, k4K, true)) + Guides(4, k4K), 480, 500));
	// Its program: 326 to 356 MiB resident, and 95 MB of shared images. No guides.
	GeneratorAsk program = Ask(Maker::Mako, k4K, false);
	program.program      = true;
	CHECK(Within(GeneratorMiB(program), 326 + 95 + 31, 356 + 95 + 34));
}

PICTURE_TEST(GeneratorMemoryFollowsTheSizes) {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		const long full = GeneratorMiB(Ask(maker, k4K, false)), small = GeneratorMiB(Ask(maker, k1080p, false));
		CHECK(small < full - 60 && small > 0);
		CHECK(GeneratorMiB(Ask(maker, k4K, true)) > full + 30);
		auto dynamic           = Ask(maker, k4K, false);
		dynamic.choice.dynamic = true;
		CHECK(GeneratorMiB(dynamic) > full + 30); // another frame waits
		auto finer   = Ask(maker, k4K, false);
		finer.guides = {1922, 1080};
		CHECK(GeneratorMiB(finer) > full + 40);
	}
}
