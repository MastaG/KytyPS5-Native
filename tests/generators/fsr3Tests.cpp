// The FSR 3 generator with FidelityFX's own code, over a device that keeps books (fakeVulkan.h).
#include "generators/fsr3World.h"
#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "graphics/picture/framegen/fsr3/motionCheckRules.h"
#include "picture/check.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <utility>
#include <vector>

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

// Without memory for the pictures without HUD, frames are generated from the scene with it: from every one, for with every second one the HUD
// would come and go. At the dynamic cadence, where there are two such pictures in turn and optical flow's small picture shows which was taken.
PICTURE_TEST(Fsr3WithoutMemoryForHudFreePictures) {
	const auto sources = [](long fail_at) { // of six frames: whether each was made from the presenter's picture. None: not generated at all
		Fsr3World w({}, fail_at);
		(void)w.Dynamic();
		(void)FakeVulkan::TakeScaled();
		for (int i = 0; i < 6; i++) (void)w.Dynamic();
		return w.off ? std::vector<bool> {} : FakeVulkan::TakeScaled();
	};
	const std::vector<bool> without(6, false), with(6, true);
	CHECK(sources(0) == without);
	const long calls = [] {
		Fsr3World w;
		(void)w.Dynamic();
		return FakeVulkan::LastImage();
	}();
	int fell_back = 0;
	for (long at = 1; at <= calls; at++) {
		const auto got = sources(at);
		CHECK(got.empty() || got == without || got == with);
		fell_back += got == with ? 1 : 0;
	}
	CHECK(fell_back == 2); // the first or the second of the two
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
				if (pictures == w.off || (w.off && FakeVulkan::Living() != 0)) {
					std::fprintf(stderr, "failing call %ld of %ld: pictures %d, off %d (%s), %s\n", at, calls, pictures, w.off, w.why.c_str(), FakeVulkan::Inventory().c_str());
				}
				CHECK(pictures != w.off);
				CHECK(pictures || (w.why == "it could not start" && FakeVulkan::Living() == 0)); // (and holds nothing while it is kept)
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

// A picture format it cannot take is told at both cadences, once, and the player hears it when pictures are generated again.
PICTURE_TEST(Fsr3TellsOfAFormat) {
	constexpr auto kUsual = vk::Format::eA2B10G10R10UnormPack32, kOdd = vk::Format::eR16G16B16A16Sfloat;
	for (const bool dynamic: {false, true}) {
		Fsr3World  w;
		const auto next = [&](vk::Format format) {
			if (format != w.format) w.Pause(); // (the presenter pairs only frames that are alike)
			w.format = format;
			return dynamic ? w.Dynamic() : w.Fixed();
		};
		CHECK(!next(kUsual) && next(kUsual) && w.told_running == 1);
		CHECK(!next(kOdd) && !next(kOdd) && w.off && w.why == "it can't use this game's picture format" && w.told_off == 1);
		for (int i = 1; i < Fsr3::Interruption::kOver; i++) (void)next(kUsual);
		CHECK(w.off && !next(kOdd) && w.told_off == 1); // one odd frame among the usual ones: no news
		for (int i = 1; i < Fsr3::Interruption::kOver; i++) (void)next(kUsual);
		CHECK(w.off && next(kUsual) && !w.off && w.told_running == 2);
		CHECK(!next(kOdd) && w.off && w.told_off == 2);
		w.size = {2560, 1440}; // everything is made anew, which tells at once: not a second time after some frames
		for (int i = 0; i <= Fsr3::Interruption::kOver; i++) (void)next(kUsual);
		CHECK(!w.off && w.told_running == 3);
	}
}

// The motion check runs where it is switched on, and only there it has pipeline and images.
PICTURE_TEST(Fsr3ChecksMotion) {
	const auto checks = [](Fsr3::Settings settings, bool dynamic) { // dispatches at the second frame
		Fsr3World w(settings);
		(void)(dynamic ? w.Dynamic() : w.Fixed());
		(void)FakeVulkan::TakePushes();
		CHECK(dynamic ? w.Dynamic() : w.Fixed());
		const auto pushes = FakeVulkan::TakePushes();
		const auto n      = std::count_if(pushes.begin(), pushes.end(), [](const auto& p) { return p.constants.size() == sizeof(Fsr3::CheckNumbers); });
		const int  images = FakeVulkan::Living("Image");
		CheckRules();
		return std::pair(static_cast<int>(n), images);
	};
	Fsr3::Settings usual, never, both, small;
	never.motion_check        = false;
	both.motion_check_dynamic = true;
	small.working_height      = 1080;
	const auto on = checks(usual, false), off = checks(never, false);
	CHECK(on.first == 2 && off.first == 0 && on.second == off.second + 4);
	CHECK(checks(small, false).first == 2);
	const auto dynamic = checks(usual, true), dynamic_on = checks(both, true);
	CHECK(dynamic.first == 0 && dynamic_on.first == 2 && dynamic_on.second == dynamic.second + 4);
}

// The game's depth becomes known only later: the contexts are made again for it, once, and frames go on.
PICTURE_TEST(Fsr3TakesALateDepth) {
	for (const bool dynamic: {false, true}) {
		Fsr3World  w;
		const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
		CHECK(!next() && next());
		const long before = FakeVulkan::LastImage();
		w.depth_flags     = 0;
		for (int i = 1; i < Fsr3::DepthConvention::kStands; i++) CHECK(next());
		CHECK(FakeVulkan::LastImage() == before);
		CHECK(!next() && next() && FakeVulkan::LastImage() > before); // (a new history)
		const long after = FakeVulkan::LastImage();
		for (int i = 0; i < 40; i++) CHECK(next());
		CHECK(FakeVulkan::LastImage() == after && !w.off);
		CheckRules();
	}
}

// Guides that cannot be used: told when it lasts.
PICTURE_TEST(Fsr3TellsOfUnusableGuides) {
	for (const bool dynamic: {false, true}) {
		Fsr3World  w;
		const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
		CHECK(!next() && next());
		w.fov_y = 0;
		for (int i = 0; i < 119; i++) CHECK(!next() && !w.off);
		CHECK(!next() && w.off && w.why == "this game's depth and motion can't be used");
		w.fov_y = 1;
		for (int i = 0; i < Fsr3::Interruption::kOver; i++) (void)next();
		CHECK(!w.off);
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
