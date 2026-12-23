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

// Whatever fails at the start: either pictures are generated all the same, or the player is told that they are not. When the generator goes
// nothing is left. (Up to its last image: FidelityFX does not check the views it makes at each dispatch.)
PICTURE_TEST(Fsr3FailedStart) {
	const auto fail_each = [](bool dynamic, uint32_t working_height) {
		Fsr3::Settings settings;
		settings.working_height = working_height;
		const auto play         = [&](Fsr3World& w) { return dynamic ? w.Dynamic() : w.Fixed(); };
		long       calls        = 0;
		{
			Fsr3World w(settings);
			CHECK(!play(w) && play(w));
			calls = FakeVulkan::LastImage();
		}
		CHECK(calls > 1000);
		for (long at = 1; at <= calls; at++) {
			{
				Fsr3World w(settings, at);
				(void)play(w);
				const bool pictures = play(w);
				if (pictures == w.off) std::fprintf(stderr, "failing call %ld of %ld: pictures %d, told that it is off %d\n", at, calls, pictures, w.off);
				CHECK(pictures != w.off);
				CHECK(pictures || w.why == "it could not start");
			}
			if (FakeVulkan::Living() != 0) std::fprintf(stderr, "failing call %ld of %ld leaves %s\n", at, calls, FakeVulkan::Inventory().c_str());
			CHECK(FakeVulkan::Living() == 0);
			CheckRules();
		}
	};
	fail_each(false, 0);
	fail_each(true, 0);
	fail_each(false, 1080);
}

// A picture format it cannot take is told at both cadences, once.
PICTURE_TEST(Fsr3TellsOfAFormat) {
	for (const bool dynamic: {false, true}) {
		Fsr3World  w;
		const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
		CHECK(!next() && next());
		w.format = vk::Format::eR16G16B16A16Sfloat;
		w.Pause();
		CHECK(!next() && !next() && w.off && w.why == "it can't use this game's picture format" && w.told_off == 1);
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
