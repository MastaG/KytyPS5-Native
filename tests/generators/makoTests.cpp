// Kyty's runtime for MAKO FG with FidelityFX's optical flow, over a device that keeps books (fakeVulkan.h).
#include "generators/makoWorld.h"
#include "graphics/picture/framegen/mako/modelOnGpu.h"
#include "graphics/picture/framegen/mako/motion.h"
#include "picture/check.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

using GeneratorTests::MakoWorld;
namespace Mako = Picture::FrameGen::Mako;

namespace {
void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
// Whether the last flow made was from measured motion, or from the title's motion vectors. None: no flow was made.
std::optional<bool> Measured() {
	std::optional<bool> measured;
	for (const auto& push: FakeVulkan::TakePushes()) {
		Mako::FlowConstants flow;
		if (push.constants.size() != sizeof(flow)) continue;
		std::memcpy(&flow, push.constants.data(), sizeof(flow));
		measured = flow.of_on != 0;
	}
	return measured;
}
} // namespace

// The usual way, with and without pictures without HUD (those need a third image): nothing is left behind and every layout is right.
PICTURE_TEST(MakoRuns) {
	const auto run = [](bool dynamic, bool hudless, vk::Format format) {
		{
			MakoWorld w({}, hudless);
			w.format        = format;
			const auto next = [&] { return dynamic ? w.Dynamic(0.3f) : w.Fixed(); };
			CHECK(!next() && next() && next() && next());
			w.hud_free = false;
			CHECK(next() && next());
			w.Pause();
			CHECK(!next() && next());
			w.size = {2560, 1440}, w.hud_free = true;
			CHECK(!next() && next() && !w.Get().Failed());
		}
		CheckRules();
		CHECK(FakeVulkan::Living() == 0);
	};
	for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
		for (const bool hudless: {false, true}) run(false, hudless, format), run(true, hudless, format);
	}
}

// A picture without HUD that is smaller than the frame (an upscaler's output below 4K in SDR) is scaled, not left out; a larger one and one of
// another shape are left out.
PICTURE_TEST(MakoScalesTheHudless) {
	struct Constants { // as makoHudless.comp has them
		int32_t  w, h, hudless_w, hudless_h;
		uint32_t offset, pitch, packed10;
	};
	const auto taken = [](vk::Extent2D size) {
		std::optional<Constants> last;
		for (const auto& push: FakeVulkan::TakePushes()) {
			Constants c;
			if (push.constants.size() != sizeof(c)) continue;
			std::memcpy(&c, push.constants.data(), sizeof(c));
			last = c;
		}
		return last && last->w == 3840 && last->h == 2160 && last->hudless_w == static_cast<int32_t>(size.width) &&
		       last->hudless_h == static_cast<int32_t>(size.height) && last->pitch == size.width && last->offset == (1u << 18u) && last->packed10 == 0;
	};
	{
		MakoWorld w({}, true);
		w.format = vk::Format::eR8G8B8A8Unorm;
		for (const vk::Extent2D size: {vk::Extent2D {3840, 2160}, vk::Extent2D {1920, 1080}, vk::Extent2D {2560, 1440}}) {
			w.hudless = size;
			(void)w.Fixed();
			CHECK(w.Fixed() && taken(size));
		}
		w.hudless = {1366, 768}; // (16:9 to a pixel)
		CHECK(w.Fixed() && taken(w.hudless));
		for (const vk::Extent2D other: {vk::Extent2D {4096, 2160}, vk::Extent2D {3840, 1080}, vk::Extent2D {1920, 2160}, vk::Extent2D {1920, 800}, vk::Extent2D {1920, 0}}) {
			w.hudless = other;
			CHECK(w.Fixed() && !taken(other) && !w.Get().Failed());
		}
	}
	{
		Mako::RuntimeSettings settings; // KYTY_MAKO_FG_HUDLESS_SCALE=0
		settings.hud.scaled = false;
		MakoWorld w(settings, true);
		w.format  = vk::Format::eR8G8B8A8Unorm;
		w.hudless = {1920, 1080};
		(void)w.Fixed();
		CHECK(w.Fixed() && !taken(w.hudless));
		w.hudless = {3840, 2160};
		CHECK(w.Fixed() && taken(w.hudless));
	}
	CheckRules();
	CHECK(FakeVulkan::Living() == 0);
}

// A frame in a format that it cannot take is not its end: the model and the images stay, and the next usual one begins a new history.
PICTURE_TEST(MakoTellsOfAFormat) {
	constexpr auto kUsual = vk::Format::eA2B10G10R10UnormPack32, kOdd = vk::Format::eB8G8R8A8Unorm;
	for (const bool dynamic: {false, true}) {
		MakoWorld  w;
		const auto next = [&](vk::Format format) {
			if (dynamic && format != w.format) w.Pause(); // (the presenter pairs only frames that are alike)
			w.format = format;
			return dynamic ? w.Dynamic() : w.Fixed();
		};
		CHECK(!next(kUsual) && next(kUsual) && w.unusable.empty());
		const long made = FakeVulkan::LastImage();
		for (size_t i = 1; i <= 3; i++) CHECK(!next(kOdd) && !w.Get().Failed() && w.unusable.size() == i && w.unusable.back() == Picture::FrameGen::Unfit::Format);
		CHECK(!next(kUsual) && next(kUsual) && next(kUsual) && FakeVulkan::LastImage() == made && w.unusable.size() == 3);
		CheckRules();
	}
}
PICTURE_TEST(MakoTellsOfUnusableGuides) { // when it lasts
	MakoWorld w;
	CHECK(!w.Fixed() && w.Fixed());
	w.guides = {4, 4};
	for (int i = 0; i < 119; i++) CHECK(!w.Fixed() && w.unusable.empty());
	CHECK(!w.Fixed() && !w.Fixed() && w.unusable.size() == 2 && w.unusable.back() == Picture::FrameGen::Unfit::Guides);
	w.guides = {1280, 720};
	CHECK(w.Fixed() && w.Fixed() && !w.Get().Failed() && w.unusable.size() == 2);
}

// Whatever fails at the start leaves nothing when the generator goes. Without optical flow the title's motion does, so not every failure is one.
// (Up to optical flow's last image: FidelityFX does not check the views it makes at each dispatch.)
static void FailEach(bool own_queue) {
	Mako::RuntimeSettings settings;
	settings.own_queue = own_queue;
	long calls         = 0;
	{
		MakoWorld w(settings, true);
		CHECK(!w.Fixed() && w.Fixed());
		calls = FakeVulkan::LastImage();
	}
	CHECK(calls > 400);
	for (long at = 1; at <= calls; at++) {
		{
			MakoWorld w(settings, true, at);
			const auto held = [&] { return w.Get().Failed() && FakeVulkan::Living() != 0; };
			CHECK(!held()); // one that failed holds nothing while the presenter keeps it: when it is made, it gives it no frame ...
			(void)w.Fixed();
			CHECK(!held()); // ... and later none after this one
			(void)w.Fixed();
		}
		if (FakeVulkan::Living() != 0) std::fprintf(stderr, "failing call %ld of %ld leaves %s\n", at, calls, FakeVulkan::Inventory().c_str());
		CHECK(FakeVulkan::Living() == 0);
		CheckRules();
	}
}
PICTURE_TEST(MakoFailedStartLeavesNothing) {
	FailEach(false);
}
PICTURE_TEST(MakoFailedStartOnItsOwnQueue) {
	FailEach(true);
}

// On the presenter's own queue, which has no blit and where everything belongs to both queues: the same frames are made. The pass that scales runs once a real
// frame, for the size optical flow measures. On the graphics queue it is not even made.
PICTURE_TEST(MakoOnAComputeQueue) {
	const auto scaled_to = [] { // (two numbers are pushed for the pass that scales alone)
		std::vector<std::array<int32_t, 2>> sizes;
		for (const auto& push: FakeVulkan::TakePushes()) {
			std::array<int32_t, 2> size {};
			if (push.constants.size() != sizeof(size)) continue;
			std::memcpy(size.data(), push.constants.data(), sizeof(size));
			const auto w = static_cast<uint32_t>(size[0]), h = static_cast<uint32_t>(size[1]);
			CHECK(push.x == (w + 7) / 8 && push.y == (h + 7) / 8);
			const std::vector<FakeVulkan::Push::Image> halved {{w * 2, h * 2, true}, {w, h, false}};
			CHECK(push.images == halved); // (the frame, filtered, into its half)
			sizes.push_back(size);
		}
		return sizes;
	};
	using Sizes = std::vector<std::array<int32_t, 2>>;
	for (const bool own_queue: {false, true}) {
		for (const bool dynamic: {false, true}) {
			for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
				for (const bool hudless: {false, true}) {
					{
						Mako::RuntimeSettings settings;
						settings.own_queue = own_queue;
						MakoWorld w(settings, hudless);
						w.format        = format;
						w.hud_moves     = hudless;
						const auto next = [&] { return dynamic ? w.Dynamic(0.3f) : w.Fixed(); };
						CHECK(!next() && next() && w.Get().NeedsGraphicsQueue() == !own_queue);
						CHECK(FakeVulkan::Living("Pipeline") >= (own_queue ? 9 : 8));
						(void)FakeVulkan::TakePushes();
						(void)FakeVulkan::TakeScaled();
						const Sizes wanted = own_queue ? Sizes {{1920, 1080}} : Sizes {};
						for (int i = 0; i < 3; i++) {
							CHECK(next());
							CHECK(scaled_to() == wanted);
							CHECK(FakeVulkan::TakeScaled().size() == (own_queue ? 0u : 1u));
						}
						w.size = {2560, 1440};
						w.Pause();
						CHECK(!next() && next() && next() && !w.Get().Failed());
						const auto sizes = scaled_to();
						CHECK(sizes.empty() == !own_queue && (sizes.empty() || (sizes.back()[0] == 1280 && sizes.back()[1] == 720)));
					}
					CheckRules();
					CHECK(FakeVulkan::Living() == 0);
				}
			}
		}
	}
}

// The model is read and its shaders are compiled where the stage's thread does errands, not where the presenter makes the generator.
PICTURE_TEST(MakoStartsAsAnErrand) {
	MakoWorld w;
	w.at_once = true;
	CHECK(FakeVulkan::Calls() == 0 && !w.Get().Ready() && !w.Get().Failed() && !w.Fixed() && !w.Dynamic() && FakeVulkan::Calls() == 0);
	w.Settle();
	CHECK(w.Get().Ready() && FakeVulkan::Living("Pipeline") == 8 && !w.Fixed() && w.Fixed());
}

PICTURE_TEST(MakoSaysThatItCouldNotStart) {
	MakoWorld w({}, false, 1);
	w.Settle();
	CHECK(w.Get().Failed() && !w.Get().Ready());
}

// The player changes his mind before, while or after it is made.
PICTURE_TEST(MakoLeftWhileItStarts) {
	for (const int when: {0, 1, 2}) {
		FakeVulkan::Restart();
		Libs::Graphics::GraphicContext graphics;
		FakeVulkan::Prepare(graphics);
		Mako::ModelOnGpu model(graphics, GeneratorTests::Scheduler(), MakoWorld::Folder(), "", false);
		if (when == 0) model.Leave();
		if (when == 1) {
			FakeVulkan::AtCall(12, [&] { // (it is still being made there, so nothing is freed here)
				const int there = FakeVulkan::Living();
				model.Leave();
				CHECK(there > 0 && FakeVulkan::Living() == there);
			});
		}
		model.Make();
		if (when == 2) CHECK(model.Now() == Mako::ModelOnGpu::State::Made && FakeVulkan::Living() > 0);
		if (when == 2) model.Leave();
		CHECK(model.Now() == Mako::ModelOnGpu::State::Left && FakeVulkan::Living() == 0 && (when != 0 || FakeVulkan::Calls() == 0));
	}
}

// The HUD mask MAKO FG's compositor reads is zeros and stays so: it is cleared when it is made, not at every frame.
PICTURE_TEST(MakoClearsTheMaskOnce) {
	MakoWorld w({}, true);
	CHECK(!w.Fixed());
	const int fills = FakeVulkan::Fills();
	CHECK(fills == 2 && w.Fixed() && w.Fixed() && FakeVulkan::Fills() == fills); // (the camera-motion block is the other)
}

// Motion is measured from the last frame optical flow has seen. MAKO FG moves pictures between two frames that follow each other, so after a
// frame it did not see the title's own motion has to do for one pair.
PICTURE_TEST(MakoMeasuresOneStep) {
	for (const bool dynamic: {false, true}) {
		MakoWorld  w;
		const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
		CHECK(!next() && Measured() == false); // optical flow is asked for ...
		CHECK(next() && Measured() == false);  // ... and was made meanwhile: the first frame it sees, with nothing before it
		CHECK(next() && Measured() == true);
		w.has_guides = false;
		CHECK(!next() && !Measured());
		w.has_guides = true;
		CHECK(next() && Measured() == false); // the frame before was not looked at
		CHECK(next() && Measured() == true);
	}
}

// A held-out sample keeps two frames from it: the one kept out, and the one the estimate is made with.
PICTURE_TEST(MakoMeasuresOneStepAfterASample) {
	Mako::RuntimeSettings settings;
	settings.dump = {.dir = MakoWorld::Folder(), .at = {0.0}, .frames = 1, .holdout = true};
	MakoWorld w(settings);
	w.size = {640, 360};
	CHECK(!w.Fixed() && Measured() == false);
	CHECK(!w.Fixed() && Measured() == false); // kept out
	CHECK(w.Fixed() && Measured() == false);  // twice the title's motion
	CHECK(w.Fixed() && Measured() == false);
	CHECK(w.Fixed() && Measured() == true);
}

// Optical flow's context is made aside, its shaders compiled there: until it is there pictures are made from the title's own motion. So at a change of size, where
// the former one goes first.
PICTURE_TEST(MakoRunsWhileOpticalFlowIsMade) {
	MakoWorld w;
	w.Settle();
	w.at_once           = true;
	const int pipelines = FakeVulkan::Living("Pipeline");
	CHECK(!w.Fixed() && Measured() == false);
	for (int i = 0; i < 5; i++) CHECK(w.Fixed() && Measured() == false);
	CHECK(FakeVulkan::Living("Pipeline") == pipelines && !w.Settled());
	w.Settle();
	CHECK(FakeVulkan::Living("Pipeline") > pipelines && w.Fixed() && Measured() == false && w.Fixed() && Measured() == true);
	const int both = FakeVulkan::Living("Pipeline");
	w.size         = {2560, 1440};
	w.Pause();
	CHECK(!w.Fixed() && w.Fixed() && Measured() == false && !w.Settled() && FakeVulkan::Living("Pipeline") == both);
	w.Settle();
	CHECK(w.Fixed() && w.Fixed() && Measured() == true && FakeVulkan::Living("Pipeline") == both);
	w.size = {3840, 2160}; // one that cannot be made leaves nothing, and the title's motion serves from then on
	w.Pause();
	CHECK(!w.Fixed());
	FakeVulkan::FailAt(20);
	w.Settle();
	CHECK(FakeVulkan::Living("Pipeline") == pipelines && !w.Get().Failed() && w.Fixed() && w.Fixed() && w.Fixed() && Measured() == false && w.Settled());
}
