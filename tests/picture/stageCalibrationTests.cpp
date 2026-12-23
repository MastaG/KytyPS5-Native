// The guide buffer of a calibration, with and without frame generation (framegen/stage.h).
#include "picture/stageWorld.h"

#include <atomic>
#include <thread>

using namespace Picture;
using namespace Picture::FrameGen;
using namespace StageTests;
using Phase = Gpu::LateBuffer::Phase;
using PictureTests::FakeKfd;
using PictureTests::KeepLog;

PICTURE_TEST(StageOfACalibration) { // it reads the same planes itself, with or without frame generation, but no picture without HUD
	constexpr long kPlanes = 45;
	World          w;
	w.facts.measuring = true;
	w.free            = kPlanes + Memory::kKeepMiB - 1;
	w.Look(3);
	CHECK(w.kfd.created == 0 && !w.stage.GuidesFor(kOutput) && KeepLog::Count("\"taa_calibration\",\"waits\":\"memory\"") == 1);
	CHECK(w.stage.MeasureWaits() && !w.stage.Holds());
	w.Choose(kFsr3); // what waits for the calibration waits for the same, and never says otherwise
	w.Look(3);
	CHECK(w.Is(State::Waiting, Why::Memory) && w.notices == 1 && w.kfd.created == 0);
	w.Choose({});
	w.free       = 5000;
	w.kfd.refuse = true; // room, and still no buffer
	w.Look(29 * kLooksASecond);
	CHECK(w.stage.MeasureWaits() && w.kfd.created == 0 && KeepLog::Count("\"what\":\"frame generation guide buffer\"") == 1);
	w.kfd.refuse = false; // it is tried again, not for ever later
	w.Look(2 * kLooksASecond);
	CHECK(!w.stage.MeasureWaits());
	CHECK(w.kfd.created == 1 && w.kfd.bytes >> 20u == kPlanes && w.stage.GuidesFor(kOutput) && !w.images.HasPictures() && !w.stage.Runs() && w.Is(State::Off));
	for (const Choice& c: {kFsr3, kRuntime}) { // one reads the motion that is not known yet, the other would do without the pictures for good
		w.Choose(c);
		w.Look(2);
		CHECK(w.Is(State::Waiting, Why::Measuring) && !w.stage.Runs() && w.starts == 0);
	}
	w.Choose(kProgram); // reads nothing
	w.Look(2);
	CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.stage.GuidesFor(kOutput));
	w.Choose(kFsr3);
	CHECK(w.stage.GuidesFor(kOutput)); // (at once: not a frame of it is missed)
	w.Look(4);
	CHECK(w.stage.GuidesFor(kOutput) && w.kfd.freed == 0 && w.made.choice.maker == Maker::None); // the calibration goes on
	w.facts.measuring = false;
	w.Look(5 * kLooksASecond + 4);
	CHECK(w.Is(State::Running) && w.kfd.freed == 1 && w.kfd.created == 2 && w.images.HasPictures()); // another buffer, with the pictures
}

PICTURE_TEST(StageAfterACalibration) { // its buffer has no pictures without HUD: a start does not take it over, however close the two are
	for (const bool guard: {false, true}) {
		World w(guard);
		w.facts.measuring = true;
		if (!guard) w.Choose(kFsr3);
		w.Look(3);
		CHECK(w.kfd.created == 1 && w.starts == 0);
		w.facts.measuring = false; // it ends, and frame generation is chosen before the next look
		if (guard) w.Choose(kFsr3);
		w.Look(3 * kLooksASecond);
		CHECK(w.Is(State::Running) && w.kfd.freed == 1 && w.kfd.created == 2 && w.images.HasPictures());
	}
}

PICTURE_TEST(StageOfABufferThatStays) { // it does not suit the next choice and does not go: that one waits, and says for what
	World w;
	w.facts.measuring = true;
	w.Look(2);
	const int queued  = w.images.sets.Reserve(1); // on its way through the GPU, for long: the game loads
	w.facts.measuring = false;
	w.Choose(kFsr3);
	w.Look(2 * kLooksASecond);
	CHECK(w.Is(State::Waiting) && w.notices == 0);
	w.Look(30 * kLooksASecond);
	CHECK(w.Is(State::Waiting, Why::LastRun) && w.starts == 0 && w.kfd.created == 1 && w.notices == 1 && w.told == "waits: the images of its last run are still in use");
	w.images.sets.Complete(queued);
	w.Look(10 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.kfd.freed == 1 && w.images.HasPictures() && w.notices == 1);
}

PICTURE_TEST(StageOtherLines) { // MAKO FG with KYTY_MAKO_FG_GUIDE_LINES: FSR 3's buffer has too few for it
	World w;
	World::runtime_lines = 1080;
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.images.Layout().plane.h == 720);
	w.Choose(kRuntime);
	w.Look(3 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.made.choice == kRuntime && w.images.Layout().plane.h == 1080 && w.kfd.freed == 1);
}

PICTURE_TEST(StageOfACalibrationWithoutMemory) { // both from the game's start: the player reads one reason, the one that holds
	World w;
	w.facts.measuring = true;
	w.free            = 60;
	w.Choose(kFsr3);
	w.Look(20);
	CHECK(w.Is(State::Waiting, Why::Memory) && w.notices == 1 && w.kfd.created == 0);
}

PICTURE_TEST(StageCalibrationAndUpscaler) { // the upscaler starts as the calibration ends: it waits for the buffer, which is not lent out for good
	const auto may_start = [](const World& w) { return Memory::MayTake(Memory::Stage::Upscaler, {.framegen_holds = w.stage.Holds()}); };
	World      w;
	w.facts = {.upscaler_ahead = true, .measuring = true}; // (ahead as soon as it is chosen; the calibration does not wait for it)
	w.Look(2);
	CHECK(w.kfd.created == 1 && w.stage.HeldMiB() == 45 && !may_start(w));
	w.facts.measuring = false; // the stage has not looked yet
	CHECK(!may_start(w));
	w.Look(3);
	CHECK(may_start(w) && w.kfd.freed == 1 && w.stage.HeldMiB() == 0);
}

PICTURE_TEST(StageOfARuntimeWhileMeasuring) { // MAKO FG measures its own motion: with a buffer of its own it need not wait for the game's
	World w;
	w.Choose(kRuntime);
	w.Look(2);
	w.facts.measuring = true;
	w.Look(4);
	CHECK(w.Is(State::Running) && w.kfd.created == 1);
	w.Choose({});
	w.Look(4);
	CHECK(w.kfd.freed == 0 && w.stage.GuidesFor(kOutput)); // the calibration has it now
	w.facts.measuring = false;
	w.Look(4);
	CHECK(w.HasNothing() && !w.stage.GuidesFor(kOutput));
}

PICTURE_TEST(StageOfACalibrationOnItsThread) { // refused at first and never told of the memory that is free later: it looks by itself
	static std::atomic<bool> measuring {true};
	static std::atomic<long> free {60};
	FakeKfd::Install();
	auto& images = *new RoleImages; // (never destroyed, as in play: the thread goes on)
	auto& stage  = *new Stage({.facts = [] { return Stage::Facts {.measuring = measuring.load()}; }, .plan = World::Plan,
	                           .memory = [] { return Memory::SystemMemory {.available = free.load()}; }, .before_guides = [] { return true; }, .changed = [] {}},
	                          images, true);
	(void)stage.GuidesFor(kOutput);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	CHECK(!images.Ready());
	free = 9000;
	CHECK(PictureTests::Soon([&] { return static_cast<bool>(stage.GuidesFor(kOutput)); }));
	measuring = false;
	CHECK(PictureTests::Soon([&] {
		stage.FlipPassed();
		return !stage.Holds() && images.State() == Phase::None;
	}));
}
