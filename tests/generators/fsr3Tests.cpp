// The FSR 3 generator with FidelityFX's own code, over a device that keeps books (fakeVulkan.h).
#include "generators/fsr3World.h"
#include "picture/check.h"

#include <cstdio>
#include <limits>

using GeneratorTests::Fsr3World;
namespace Fsr3 = Picture::FrameGen::Fsr3;

namespace {
void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
} // namespace

// A frame whose upscaling was not Kyty's comes with planes of 0x0 and no numbers (tests/picture-golden/fsr3_stand_in_guides.txt). It is shown
// without a picture before it, and the next one starts a new history.
PICTURE_TEST(Fsr3RefusesGuidesOfNoSize) {
	for (const bool dynamic: {false, true}) {
		{
			Fsr3World  w;
			const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
			CHECK(!next() && next());
			w.guides = {0, 0};
			CHECK(!next() && !next());
			w.guides   = {1280, 720};
			w.mv_scale = std::numeric_limits<float>::quiet_NaN();
			CHECK(!next() && !next());
			w.mv_scale = 1.0f;
			CHECK(!next() && next() && !w.off);
		}
		CheckRules();
	}
}

// Whatever fails at the start, when the generator goes nothing is left. (Up to its last image: FidelityFX does not check the views it makes at
// each dispatch.)
PICTURE_TEST(Fsr3FailedStartLeavesNothing) {
	long calls = 0;
	{
		Fsr3World w;
		CHECK(!w.Fixed() && w.Fixed());
		calls = FakeVulkan::LastImage();
	}
	CHECK(calls > 1000);
	for (long at = 1; at <= calls; at++) {
		{
			Fsr3World w({}, at);
			CHECK(!w.Fixed());
			(void)w.Fixed();
		}
		if (FakeVulkan::Living() != 0) std::fprintf(stderr, "failing call %ld of %ld leaves %s\n", at, calls, FakeVulkan::Inventory().c_str());
		CHECK(FakeVulkan::Living() == 0);
		CheckRules();
	}
}

// The usual way, at both cadences: the first frame fills the history, each later one gives a picture, and nothing is left behind.
PICTURE_TEST(Fsr3Runs) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm, vk::Format::eB8G8R8A8Unorm}) {
			for (const uint32_t lines: {0u, 1080u}) {
				Fsr3::Settings settings;
				settings.working_height = lines;
				{
					Fsr3World w(settings);
					w.format        = format;
					const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
					CHECK(!next() && next() && next() && next());
					w.Pause();
					CHECK(!next() && next());
					w.size = {2560, 1440};
					w.Pause();
					CHECK(!next() && next() && !w.off);
				}
				CheckRules();
				CHECK(FakeVulkan::Living() == 0);
			}
		}
	}
}
