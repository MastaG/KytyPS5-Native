// The FSR 3 generator with FidelityFX's own code, over a device that keeps books (fakeVulkan.h).
#include "generators/fsr3World.h"
#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "graphics/picture/framegen/fsr3/motionCheckRules.h"
#include "graphics/picture/framegen/fsr3/scaler.h"
#include "picture/check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <thread>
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
constexpr long kScalerCalls = 7; // sampler, set layout, pipeline layout, module, pipeline, and two views

// Any call of the pass that scales can fail: it is told once, nothing is recorded with it, and nothing of it stays.
int g_scaler_told = 0;
PICTURE_TEST(Fsr3ScalerFails) {
	constexpr auto          kFormat = vk::Format::eR8G8B8A8Unorm;
	constexpr vk::Extent2D  kFrom {1920, 1080}, kTo {960, 540};
	const vk::CommandBuffer command(reinterpret_cast<VkCommandBuffer>(0x77));
	for (long at = 0; at <= kScalerCalls; at++) { // (0: none)
		FakeVulkan::Restart();
		Libs::Graphics::GraphicContext g;
		FakeVulkan::Prepare(g);
		FakeVulkan::HasOwnQueue(g);
		const auto from = FakeVulkan::PresenterImage(kFrom, kFormat, vk::ImageLayout::eTransferSrcOptimal);
		const auto to   = FakeVulkan::PresenterImage(kTo, kFormat, vk::ImageLayout::eTransferDstOptimal);
		const int  before = FakeVulkan::Living();
		g_scaler_told     = 0;
		Fsr3::Health health([](Picture::FrameGen::Trouble) { g_scaler_told++; });
		Fsr3::Scaler scaler(g, Fsr3::Queues::Any, health, [](uint64_t) { return true; });
		if (at != 0) FakeVulkan::FailAt(at);
		for (int i = 0; i < 2; i++) scaler.Scale(command, from, kFrom, to, kTo, kFormat);
		CHECK(g_scaler_told == (at != 0 ? 1 : 0) && health.Failed() == (at != 0));
		CHECK(FakeVulkan::TakePushes().size() == (at != 0 ? 0u : 2u));
		scaler.Submitted(1);
		scaler.Free();
		CHECK(FakeVulkan::Living() == before && !scaler.Made());
		CheckRules();
	}
}

PICTURE_TEST(Fsr3FailedStart) {
	const auto fail_each = [](bool dynamic, uint32_t working_height, bool own_queue = false) {
		Fsr3::Settings settings;
		settings.own_queue      = own_queue;
		settings.working_height = working_height;
		const auto play         = [&](Fsr3World& w) { return dynamic ? w.Dynamic() : w.Fixed(); };
		long       calls = 0, first = 1;
		{
			Fsr3World w(settings);
			CHECK(!play(w) && play(w));
			calls = FakeVulkan::LastImage();
			CHECK(calls > 1000);
			if (own_queue) { // (up to there it is the same as without; then come the pass that scales and its views)
				first = calls;
				calls += kScalerCalls; // (later ones are FidelityFX's too, which does not look whether its views could be made)
				CHECK(FakeVulkan::Calls() >= calls);
			}
		}
		for (long at = first; at <= calls; at++) {
			{
				Fsr3World w(settings, at);
				(void)play(w);
				const bool pictures = play(w);
				if (pictures == w.off || (w.off && FakeVulkan::Living() != 0)) {
					std::fprintf(stderr, "failing call %ld of %ld: pictures %d, off %d (%d), %s\n", at, calls, pictures, w.off, static_cast<int>(w.why), FakeVulkan::Inventory().c_str());
				}
				CHECK(pictures != w.off);
				CHECK(pictures || (w.why == Picture::FrameGen::Trouble::NoStart && FakeVulkan::Living() == 0)); // (and holds nothing while it is kept)
			}
			if (FakeVulkan::Living() != 0) std::fprintf(stderr, "failing call %ld of %ld leaves %s\n", at, calls, FakeVulkan::Inventory().c_str());
			CHECK(FakeVulkan::Living() == 0);
			CheckRules();
		}
	};
	fail_each(false, 0);
	fail_each(true, 0);
	fail_each(false, 1080);
	fail_each(false, 0, true);
	fail_each(true, 1080, true);
}

// A frame that could not be scaled is not one to show: the generator is off at that very frame.
PICTURE_TEST(Fsr3ShowsNoUnscaledFrame) {
	for (const bool dynamic: {false, true}) {
		bool all_worked = false;
		for (int which = 1; !all_worked; which++) {
			CHECK(which < 20);
			Fsr3::Settings settings;
			settings.own_queue      = true;
			settings.working_height = 1080;
			Fsr3World  w(settings);
			const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
			CHECK(!next() && next());
			FakeVulkan::FailUsageView(which);
			const bool shown = next();
			CHECK(shown != w.off);
			all_worked = shown;
			CHECK(!all_worked || which > 4); // (two each to shrink a frame and to bring the generated one up)
		}
	}
}

// What the own queue may still use is waited for there before it is freed.
PICTURE_TEST(Fsr3WaitsForBothQueues) {
	{
		Fsr3::Settings settings;
		settings.own_queue = true;
		Fsr3World w(settings);
		CHECK(!w.Fixed() && w.Fixed());
		const int waits = FakeVulkan::OwnQueueWaits();
		w.guide_buffer++;
		CHECK(w.Fixed() && FakeVulkan::OwnQueueWaits() == waits + 1);
	}
	for (const auto queues: {Fsr3::Queues::Graphics, Fsr3::Queues::Any}) {
		FakeVulkan::Restart();
		Libs::Graphics::GraphicContext g;
		FakeVulkan::Prepare(g);
		if (queues == Fsr3::Queues::Any) FakeVulkan::HasOwnQueue(g);
		Fsr3::OwnedImage image;
		const auto       fit = [&](uint32_t width) { return Fsr3::FitImage(g, image, vk::Format::eR8G8B8A8Unorm, {width, 720}, queues); };
		CHECK(fit(1280) && fit(1280) && FakeVulkan::OwnQueueWaits() == 0);
		CHECK(fit(1920) && FakeVulkan::OwnQueueWaits() == (queues == Fsr3::Queues::Any ? 1 : 0));
		Fsr3::FreeImage(g, image);
		CheckRules();
	}
}

// On the presenter's own queue: nothing that only the graphics queue can do, and nothing made for one queue alone (CheckRules).
PICTURE_TEST(Fsr3OnAComputeQueue) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm, vk::Format::eB8G8R8A8Unorm}) {
			for (const int how: {0, 1, 2, 3}) {
				Fsr3::Settings settings;
				settings.own_queue            = true;
				settings.working_height       = how == 1 ? 1080 : 0;
				settings.check_from_flow_copy = how == 2;
				settings.flow_from_frame      = how != 2;
				settings.motion_check_dynamic = true;
				{
					Fsr3World w(settings);
					w.format        = format;
					w.hud_moves     = how == 3;
					w.hudless       = how == 3 ? vk::Extent2D {2560, 1440} : w.size;
					const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
					CHECK(!next());
					(void)FakeVulkan::TakePushes();
					CHECK(next());
					const auto pushes = FakeVulkan::TakePushes(); // (two numbers are pushed for the pass that scales alone)
					CHECK(std::any_of(pushes.begin(), pushes.end(), [](const auto& p) { return p.constants.size() == 8; }));
					for (int i = 0; i < 6; i++) CHECK(next()); // (FidelityFX keeps the views of its last frames)
					w.passed = w.Submitted(); // the GPU falls behind, and comes along again
					const int views = FakeVulkan::Living("ImageView");
					for (int i = 0; i < 10; i++) CHECK(next());
					CHECK(FakeVulkan::Living("ImageView") > views);
					w.passed = ~0ull;
					CHECK(next() && FakeVulkan::Living("ImageView") <= views);
					w.size = {2560, 1440};
					w.Pause();
					CHECK(!next() && next() && !w.off);
				}
				CHECK(FakeVulkan::OwnQueueWaits() > 0); // before anything is freed
				CHECK(FakeVulkan::TakeScaled().empty());
				CheckRules();
				CHECK(FakeVulkan::Living() == 0);
			}
		}
	}
}

// Every frame in a picture format it cannot take is told, at both cadences, and what it has stays for the usual ones that come between and after them. Whether
// that is news the stage decides (StageFramesOfNoUse).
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
		const long made = FakeVulkan::LastImage();
		CHECK(!next(kOdd) && !next(kOdd) && w.why == Picture::FrameGen::Trouble::Format && w.told_unusable == 2);
		CHECK(!next(kUsual) && next(kUsual) && next(kUsual) && w.told_unusable == 2);
		for (int i = 1; i <= 100; i++) CHECK(!next(kOdd) && w.told_unusable == 2 + i); // (though it was told before, and few usual ones came since)
		CHECK(!next(kUsual) && next(kUsual) && FakeVulkan::LastImage() == made && !w.off && w.told_running == 1);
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
		for (int i = 0; i < 119; i++) CHECK(!next() && w.told_unusable == 0);
		CHECK(!next() && !next() && w.told_unusable == 2 && w.why == Picture::FrameGen::Trouble::Guides);
		w.fov_y = 1;
		CHECK(!next() && next() && !w.off);
		w.fov_y = 0;
		for (int i = 0; i < 119; i++) CHECK(!next() && w.told_unusable == 2); // (counted anew)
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

// 16-bit floats only where they are asked for and the device has them; else FidelityFX's own 32-bit shaders, also on a device that has them.
PICTURE_TEST(Fsr3HalfPrecision) {
	for (const bool asked: {false, true}) {
		for (const bool has: {false, true}) {
			Fsr3::Settings settings;
			settings.half_precision = asked;
			settings.filtered_reads = has; // (it goes with either)
			{
				Fsr3World w(settings, 0, has);
				CHECK(!w.Fixed() && w.Fixed() && w.Fixed() && !w.off);
				CHECK((FakeVulkan::HalfShaders() > 0) == (asked && has));
			}
			CheckRules();
			CHECK(FakeVulkan::Living() == 0);
		}
	}
}

// ---- What takes long is made where the stage's thread does errands: PRESENT asks for it, shows the game's frames alone meanwhile, and waits for nothing.

// At the start, and at a change of the frames' size. There the former contexts go first, once the GPU is through them, so that the memory is never there twice.
PICTURE_TEST(Fsr3IsMadeAsAnErrand) {
	for (const bool dynamic: {false, true}) {
		{
			Fsr3World  w;
			const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
			w.aside         = true;
			w.passed        = 0;
			const long calls = [&] { return (void)next(), FakeVulkan::Calls(); }();
			for (int i = 0; i < 5; i++) CHECK(!next());
			CHECK(FakeVulkan::Calls() == calls && FakeVulkan::Living("Pipeline") == 0 && FakeVulkan::Living("Image") == 0 && !w.off && !w.Settled()); // (the guide buffer alone)
			w.Turn();
			CHECK(w.Settled() && FakeVulkan::Living("Pipeline") > 10);
			CHECK(!next() && next() && next() && !w.off);

			const uint64_t before = FakeVulkan::Bytes(), pipelines = static_cast<uint64_t>(FakeVulkan::Living("Pipeline"));
			w.size = {2560, 1440};
			w.Pause();
			CHECK(!next());
			w.passed = w.Submitted() - 2; // (the GPU still works with the last picture)
			w.Turn();
			CHECK(!w.Settled() && !next() && FakeVulkan::Bytes() == before && static_cast<uint64_t>(FakeVulkan::Living("Pipeline")) == pipelines);
			w.passed           = w.Submitted();
			static int  images = 0;
			static bool looked = false;
			looked             = false;
			FakeVulkan::AtCall(FakeVulkan::Calls() + 1, [] { looked = true, images = FakeVulkan::Living("Image") + FakeVulkan::Living("Pipeline"); });
			w.Turn();
			CHECK(looked && images == 0 && w.Settled() && FakeVulkan::Bytes() < before);
			CHECK(!next() && next() && !w.off);
		}
		CheckRules();
		CHECK(FakeVulkan::Living() == 0);
	}
}

// The frames change again while it is made: that one is of no use, and goes. What cannot be made is told once.
PICTURE_TEST(Fsr3ErrandOfAFormerSize) {
	{
		Fsr3World w;
		w.aside = true;
		CHECK(!w.Fixed());
		w.size = {2560, 1440};
		w.Pause();
		CHECK(!w.Fixed());
		w.Turn();
		CHECK(!w.Fixed()); // (it is there now, for the former size)
		CHECK(!w.Fixed());
		w.Turn();
		CHECK(!w.Fixed() && w.Fixed() && !w.off && w.told_off == 0);
		w.size = {3840, 2160};
		w.Pause();
		CHECK(!w.Fixed());
		FakeVulkan::FailAt(50);
		w.Turn();
		CHECK(w.off && w.told_off == 1 && w.why == Picture::FrameGen::Trouble::Stopped && !w.Fixed() && !w.Fixed() && w.told_off == 1);
		CHECK(w.Settled() && FakeVulkan::Living() == 0);
	}
	CheckRules();
}

// The player leaves it before, while or after it is made, or while the GPU has yet to get through the former one.
PICTURE_TEST(Fsr3LeftWhileItIsMade) {
	for (const int when: {0, 1, 2, 3}) {
		{
			Fsr3World   w;
			std::thread leaves;
			w.aside = true;
			if (when == 3) {
				CHECK(!w.Fixed());
				w.Turn();
				CHECK(!w.Fixed() && w.Fixed());
				w.size   = {2560, 1440};
				w.passed = 0;
				w.Pause();
			}
			CHECK(!w.Fixed());
			if (when == 1) FakeVulkan::AtCall(FakeVulkan::Calls() + 200, [&] { leaves = std::thread([&w] { w.Leave(); }); }); // (PRESENT, meanwhile)
			if (when == 2) w.Turn();
			if (when != 1) w.Leave();
			w.Turn();
			if (leaves.joinable()) leaves.join();
			CHECK(when != 1 || w.Settled());
			if (when == 3) CHECK(!w.Settled() && FakeVulkan::Living() > 0);
			w.passed = w.Submitted();
			w.Turn();
			CHECK(w.Settled() && FakeVulkan::Living() == 0);
		}
		CheckRules();
	}
}

PICTURE_TEST(Fsr3OnItsThreads) { // PRESENT, and the stage's thread with the errands. For the thread checker
	{
		Fsr3World w;
		w.aside = true;
		std::atomic<bool> left {false};
		std::thread       stage([&] {
            while (!left || !w.Settled()) {
                w.Turn();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
		});
		int made = 0;
		for (int i = 0; i < 600; i++) {
			if (i % 200 == 0) w.size = i % 400 == 0 ? vk::Extent2D {2560, 1440} : vk::Extent2D {3840, 2160}, w.Pause();
			made += w.Fixed() ? 1 : 0;
			std::this_thread::sleep_for(std::chrono::microseconds(500));
		}
		w.Leave();
		left = true;
		stage.join();
		CHECK(made > 100 && !w.off && FakeVulkan::Living() == 0);
	}
	CheckRules();
}
