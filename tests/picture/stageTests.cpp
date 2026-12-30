// Frame generation as a stage (stage.h): when it asks for memory, what it does with the answer, and that everything comes back.
#include "picture/stageWorld.h"

#include <atomic>
#include <memory>
#include <thread>
#include <unistd.h>

using namespace Picture;
using namespace Picture::FrameGen;
using namespace StageTests;
using Phase = Gpu::LateBuffer::Phase;
using PictureTests::FakeKfd;
using PictureTests::KeepLog;

PICTURE_TEST(StageAsksForAllBeforeItTakes) { // the last MiB: the guides, the generator and what stays free
	const long enough = World::NeedOf(kFsr3) + Memory::kKeepMiB;
	{
		World w;
		w.free = enough;
		w.Choose(kFsr3);
		w.Look(3);
		CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.made.choice == kFsr3 && w.stage.Runs() && w.told.empty());
		CHECK(w.stage.HeldMiB() == World::NeedOf(kFsr3));
	}
	World w;
	w.free = enough - 1;
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.Is(State::Refused, Why::Memory) && w.kfd.created == 0 && w.starts == 0 && !w.stage.GuidesFor(kOutput) && !w.stage.Runs() && w.stage.HeldMiB() == 0);
	CHECK(w.told == std::string("waits: ") + Control::kWaitsForMemory);
}

PICTURE_TEST(StageRefusedOnTheBoard) { // PPSA21564, 2026-12-23: 200 MiB were available, a guide buffer of 235 was taken, and the kernel ended the game
	World w;
	w.free = 200;
	w.Choose(kFsr3);
	w.Look(600 * kLooksASecond);
	CHECK(w.kfd.created == 0 && w.starts == 0 && w.free == 200 && w.notices == 1); // ten minutes: nothing is taken, and it is said once
	CHECK(w.memory_reads <= 600 * kLooksASecond + 1);
	w.free = 5000; // another area of the game
	w.Look(5 * kLooksASecond - 1);
	CHECK(w.Is(State::Refused, Why::Settling) && w.kfd.created == 0);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.starts == 1 && w.told.empty() && w.notices == 1);
}

// The upscaler has lost its memory and is back within seconds: frame generation does not begin before it. One that runs goes on until the start has found room with what it holds.
PICTURE_TEST(StageLetsTheUpscalerBackFirst) {
	World w;
	w.facts.upscaler_soon = true;
	w.Choose(kFsr3);
	w.Look(20 * kLooksASecond);
	CHECK(w.Is(State::Waiting, Why::Upscaler) && w.starts == 0 && w.kfd.created == 0);
	w.facts.upscaler_soon = false;
	w.Look(6 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.starts == 1);
	w.facts.upscaler_soon = true;
	w.Look(20);
	CHECK(w.Is(State::Running) && w.starts == 1);
	w.facts = {.upscaler_ahead = true};
	w.Look(20);
	CHECK(w.Is(State::Running) && w.starts == 1);
	w.facts.upscaler_takes = true;
	w.Look();
	CHECK(w.Is(State::Paused, Why::Upscaler));
}

PICTURE_TEST(StageWaitsForAFrame) { // no memory is taken before a frame of the game's could use it
	World w;
	w.Choose(kFsr3);
	for (int i = 0; i < 20; i++) {
		w.Flip();
		g_now += 0.25;
		w.stage.Turn();
	}
	CHECK(w.Is(State::Waiting) && w.memory_reads == 0 && w.told.empty() && w.kfd.created == 0);
	w.Look(2);
	CHECK(w.Is(State::Running));
	World program; // MAKO FG's own program reads no guides
	program.Choose(kProgram);
	program.stage.Turn();
	CHECK(program.Is(State::Starting) && program.kfd.created == 0);
}

PICTURE_TEST(StagePauseGivesEverythingBack) { // PPSA26344, 2026-12-23: 28 MiB were left, and the pause kept the guide buffer
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	const int  set = w.images.sets.Reserve(7);
	GuideFrame shown;
	w.images.sets.Record({.seq = 7, .set = set}, {});
	w.images.sets.Complete(set);
	CHECK(w.images.Take(0, 7, &shown));
	const int queued = w.images.sets.Reserve(8); // on its way through the GPU

	w.free = w.Taken() + 28;
	w.Look(1, 0);
	CHECK(w.Is(State::Paused, Why::Memory) && !w.stage.Runs() && !w.stage.GuidesFor(kOutput) && w.images.State() == Phase::Leaving && w.stage.Holds());
	const auto look = [&w](int flips) { // (the game has the memory it wants)
		w.free = 300;
		w.Look(1, flips);
		return w.kfd.freed;
	};
	CHECK(look(0) == 0 && w.made.choice.maker != Maker::None); // the presenter has not flipped yet
	CHECK(look(40) == 0 && w.made.choice.maker == Maker::None); // the generator goes with its next flip; the sets are still out
	w.images.sets.Release(shown.set);
	CHECK(look(40) == 0);
	w.images.sets.Complete(queued);
	CHECK(look(0) == 1 && w.HasNothing() && w.images.sets.Newest() == 0);
	CHECK(w.told == std::string("waits: ") + Control::kWaitsForMemory && w.notices == 1);

	w.free = 5000; // back, by the same question and with another buffer: its first run was short, so after 10 s
	w.Look(10 * kLooksASecond - 1);
	CHECK(w.kfd.created == 1);
	w.Look(3);
	uint64_t  bytes = 0, number = 0;
	const int fd = w.images.File(&bytes, &number);
	CHECK(w.Is(State::Running) && w.kfd.created == 2 && w.starts == 2 && number == 2 && fd >= 0 && close(fd) == 0 && w.notices == 1);
}

PICTURE_TEST(StageWaitsForThePresenter) { // the generator has the buffer imported: freeing it here would give nothing back
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	w.stage.Choose({});
	for (int i = 0; i < 10; i++) { // the game goes on, the presenter does not flip
		for (int k = 0; k < 15; k++) w.stage.FlipPassed();
		g_now += 0.25;
		w.stage.Turn();
	}
	CHECK(w.kfd.freed == 0 && w.stage.Holds());
	w.Choose({});
	w.Look(1);
	CHECK(w.kfd.freed == 1 && w.HasNothing());
}

PICTURE_TEST(StageWaitsForWrittenCommands) { // a picture without HUD that no set stands for: the GPU has made it before its frame's flip
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	auto use = std::make_unique<Gpu::LateBuffer::Use>(w.images.Enter()); // RECORD is writing commands
	CHECK(*use);
	w.Choose({});
	CHECK(w.Is(State::Off) && !w.stage.Runs());
	w.Look(4, 40);
	CHECK(w.kfd.freed == 0);
	use.reset();
	w.Look(1, 0);
	w.Look(1, 14);
	CHECK(w.kfd.freed == 0 && w.stage.Holds());
	w.Look(1, 40);
	CHECK(w.kfd.freed == 1 && w.HasNothing());
}

PICTURE_TEST(StageDoesNotFlap) { // a game that takes and returns 700 MiB, at any rate: few starts, however long it goes on
	for (const int period: {2, 5, 11, 23, 47, 90, 200, 1000}) { // looks
		World w;
		w.Choose(kFsr3);
		for (int i = 0; i < 3600 * kLooksASecond; i++) { // an hour
			w.free = i / period % 2 == 0 ? 1200 : 500;
			w.Look();
		}
		CHECK(w.starts <= (period < 500 ? 5 : 8)); // (1,000 looks: eight runs of four minutes, which is no flapping)
	}
}

PICTURE_TEST(StageDoesNotFlapAtTheEdge) { // what is free stays where it just paused, a few MiB up and down
	for (const long need = World::NeedOf(kFsr3); const long above: {-20L, 0L, 20L, 64L, 120L}) {
		World w;
		w.free = need + Memory::kKeepMiB + 10;
		w.Choose(kFsr3);
		w.Look(4);
		CHECK(w.starts == 1);
		for (int i = 0; i < 600 * kLooksASecond; i++) {
			w.free = need + (i == 0 ? Memory::Pressure::kGoneMiB - 1 : Memory::kKeepMiB - 1 + above + i % 7);
			w.Look();
		}
		CHECK(w.starts == 1 && w.Is(State::Paused, Why::Memory) && w.HasNothing() && w.notices == 1);
	}
}

// An hour of a game that grows and shrinks, with an upscaler beside frame generation. Where what frame generation gives back is enough, the upscaler never goes;
// where it is not, it goes once and stays away. What is available is short for a few seconds at a time at most, while there is something to give.
PICTURE_TEST(StageAndUpscalerForAnHour) {
	constexpr long kUpscaler = 677;
	for (const bool deep: {false, true}) {
		for (const int period: {2, 5, 23, 90, 200, 1000}) { // looks
			World                  w;
			Memory::SecondPressure rule;
			bool                   up = true;
			int                    short_for = 0, longest = 0, went = 0;
			w.Choose(kFsr3);
			for (int i = 0; i < 3600 * kLooksASecond; i++) {
				w.free = (i / period % 2 == 0 ? 2000 : deep ? 500 : 900) - (up ? kUpscaler : 0);
				w.Look();
				const auto now = w.Reads();
				if (up && rule.TooMuch(now, w.stage.Holds())) up = false, went++;
				const bool gives = up || w.stage.Holds();
				short_for        = now.available < Memory::Pressure::kLowMiB && gives ? short_for + 1 : 0;
				longest          = std::max(longest, short_for);
			}
			CHECK(went == (deep ? 1 : 0) && up == !deep);
			CHECK(w.starts <= (period < 500 ? 5 : 8));
			CHECK(longest <= 4 * kLooksASecond);
		}
	}
}

PICTURE_TEST(StageRefusalInTheLog) { // free memory near the limit: the lack changes at every look, the log does not grow with it
	World w;
	w.free = 100;
	w.Choose(kFsr3);
	for (int i = 0; i < 60 * kLooksASecond; i++) {
		w.free = i % 2 == 0 ? 100 : 5000;
		w.Look();
	}
	CHECK(w.stage.Now().state == State::Refused && w.notices == 1 && w.starts == 0);
	const int lines = KeepLog::Count("\"state\":\"refused\"");
	CHECK(lines >= 4 && lines <= 7);
}

PICTURE_TEST(StageUpscalerFirst) { // both on at the start: frame generation asks when the upscaler's first frame is back, of what is left then
	World w;
	w.facts.upscaler_ahead = true;
	w.Choose(kFsr3);
	w.Look(40);
	CHECK(w.Is(State::Waiting, Why::Upscaler) && w.memory_reads == 0 && w.HasNothing() && w.told == "waits: the upscaler starts first");
	CHECK(Memory::MayTake(Memory::Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = w.stage.Holds()}));
	w.facts.upscaler_ahead = false;
	w.Look(5 * kLooksASecond - 1);
	CHECK(w.Is(State::Waiting, Why::Upscaler)); // the last seconds are not another reason
	w.Look(2);
	CHECK(w.Is(State::Running) && w.notices == 1);

	w.facts.upscaler_ahead = w.facts.upscaler_takes = true; // another upscaler starts: it waits until frame generation has given way, all of it
	w.stage.Turn();
	CHECK(w.Is(State::Paused, Why::Upscaler) && !Memory::MayTake(Memory::Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = w.stage.Holds()}));
	w.Look(3);
	CHECK(w.HasNothing() && Memory::MayTake(Memory::Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = w.stage.Holds()}));
	w.free  = 400; // it leaves too little
	w.facts = {};
	w.Look();
	CHECK(w.Is(State::Paused, Why::Memory) && w.notices == 3);
}

PICTURE_TEST(StageUpscalerAtTheSameMoment) { // its start began while frame generation read the memory: one of the two must see the other
	World w;
	w.meanwhile = [](World& o) {
		o.facts.upscaler_ahead = true;
		CHECK(Memory::MayTake(Memory::Stage::Upscaler, {.framegen_holds = o.stage.Holds()})); // so it takes what is free
	};
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.Is(State::Paused, Why::Upscaler) && w.HasNothing() && w.kfd.created == 0);
}

PICTURE_TEST(StageLateWork) { // the last picture of the old generator is not the first of the next
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	w.stage.Choose(kFsr3Dynamic);
	w.stage.Worked(); // the presenter has not heard of it yet
	w.works = false;
	w.chosen = kFsr3Dynamic;
	w.Look(4);
	CHECK(w.made.choice == kFsr3Dynamic && w.Is(State::Starting));
}

PICTURE_TEST(StageOfFramesItCannotUse) { // the choice stands, and what the player reads is why nothing runs, not what it waited for before
	const auto run = [](World& w, int looks) { // no frame gets as far as to have guides
		for (int i = 0; i < looks; i++) {
			w.Flip();
			g_now += 0.25;
			w.stage.Turn();
		}
	};
	World w;
	w.facts.upscaler_ahead = true;
	w.Choose(kFsr3);
	run(w, 8);
	CHECK(w.Is(State::Waiting, Why::Upscaler));
	w.facts = {.unusable = true}; // the check gives up: the upscaler will not start, and no frame has guides
	run(w, 40);
	CHECK(w.Is(State::Waiting, Why::Unusable) && w.told == std::string("waits: ") + Control::kUnusable && w.memory_reads == 0 && w.HasNothing());
	w.facts = {}; // not that, but no frame yet either
	run(w, 2400);
	CHECK(w.Is(State::Waiting, Why::Frame) && w.told == std::string("waits: ") + Control::kFirstScene && w.memory_reads == 0 && w.notices == 3);
	w.Look(6 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.told.empty() && w.notices == 3);

	World scene; // refused from the start, with the upscaler that waits for the same frames: the one thing is said
	scene.facts = {.upscaler_ahead = true, .unusable = true};
	scene.Choose(kRuntime);
	run(scene, 8);
	CHECK(scene.Is(State::Waiting, Why::Unusable) && scene.notices == 1);
	scene.facts.upscaler_ahead = false;
	scene.Choose(kProgram); // reads no guides
	run(scene, 4);
	CHECK(scene.Is(State::Running));
}

PICTURE_TEST(StageOldReasonsEnd) { // the upscaler has started, and the system stays busy: a while later the player reads that
	World w;
	w.facts.upscaler_ahead = true;
	w.Choose(kFsr3);
	w.Look(4);
	w.facts.upscaler_ahead = false;
	w.stall                = 5;
	w.Look(9 * kLooksASecond);
	CHECK(w.Is(State::Waiting, Why::Upscaler));
	w.Look(2 * kLooksASecond);
	CHECK(w.Is(State::Refused, Why::Pressure) && w.told == std::string("waits: ") + Control::kWaitsForMemory);
}

PICTURE_TEST(StageAsksForTheSizeShown) { // a generator's images are as large as the frames it gets, not as the largest there could be
	World w;
	w.stage.FramesAre({1920, 1080});
	w.free = World::NeedOf(kFsr3) - 40;
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.Is(State::Starting) && w.stage.HeldMiB() == World::kGuides); // (no generator has been made yet)
	CHECK(w.stage.Hold(w.stage.Allowed(kFsr3)) && w.stage.HeldMiB() < World::NeedOf(kFsr3) - 100);
}

PICTURE_TEST(StageOfLargerFrames) { // the generator would make its images anew, larger ones, without a question
	constexpr Size kSmall {1920, 1080};
	World          w;
	w.stage.FramesAre(kSmall);
	w.Choose(kFsr3);
	w.Look(3);
	const long small = w.stage.HeldMiB();
	CHECK(w.Is(State::Running) && w.starts == 1);
	w.free = World::NeedOf(kFsr3) + Memory::kKeepMiB - 1; // room for what it has, not for what it would take
	w.stage.FramesAre(kOutput);
	CHECK(!w.stage.Runs()); // before the generator gets the first of them
	w.Look(2);
	CHECK(w.Is(State::Refused, Why::Memory) && w.starts == 1 && w.made.choice.maker == Maker::None);

	World again;
	again.stage.FramesAre(kSmall);
	again.Choose(kFsr3);
	again.Look(3);
	for (int i = 0; i < 20; i++) { // a menu of another size than the scene: one start more, not one each time
		again.stage.FramesAre(i % 2 == 0 ? kOutput : kSmall);
		again.Look(3);
	}
	CHECK(again.Is(State::Running) && again.starts == 2 && again.stage.HeldMiB() > small && again.kfd.created == 1 && again.notices == 0);

	World between; // they grow while the question for the small ones is asked
	between.stage.FramesAre(kSmall);
	between.meanwhile = [](World& o) { o.stage.FramesAre(kOutput); };
	between.Choose(kFsr3);
	between.Look(1);
	CHECK(between.Is(State::Waiting) && !between.stage.Runs());
	between.Look(2);
	CHECK(between.Is(State::Running) && between.stage.HeldMiB() == World::NeedOf(kFsr3));
}

PICTURE_TEST(StageCost) { // what the menu says a choice takes is what a start of it is asked for, whatever is there already
	World w;
	CHECK(w.stage.CostMiB({}) == 0);
	(void)w.stage.GuidesFor(kOutput);
	for (const Choice& c: {kFsr3, kFsr3Dynamic, kRuntime, kProgram}) CHECK(w.stage.CostMiB(c) == World::NeedOf(c));
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.stage.CostMiB(kFsr3) == w.stage.HeldMiB() && w.stage.CostMiB(kFsr3Dynamic) == World::NeedOf(kFsr3Dynamic));
	CHECK(w.memory_reads <= 2); // (no question of its own)
	w.stage.FramesAre({1920, 1080}); // smaller pictures: a smaller generator
	CHECK(w.stage.CostMiB(kFsr3) < World::NeedOf(kFsr3) - 100);
}

PICTURE_TEST(StageThatFails) {
	World w;
	w.kfd.refuse = true;
	w.Choose(kFsr3);
	w.Look(8);
	CHECK(w.Is(State::Failed) && w.told == "off: it could not start" && w.notices == 1 && w.kfd.created == 0 && w.starts == 0 && !w.stage.Holds());
	w.kfd.refuse = false;
	w.Look(400);
	CHECK(w.Is(State::Failed)); // not again by itself
	w.Choose(kFsr3); // but when the player chooses it again
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty());

	w.works = false; // the generator is lost: 2 s later everything is back
	w.Look();
	w.stage.Broke("it stopped by itself");
	w.Look(7);
	CHECK(w.Is(State::Running) && w.told.empty());
	w.stage.Broke("it stopped by itself"); // (some say it at every frame)
	w.Look();
	CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself");
	w.Look(3);
	CHECK(w.HasNothing() && w.Is(State::Failed));
	w.stage.FramesAre(kOutput); // frames of another format may work
	w.works = true;
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty());
	w.stage.FramesAre(kOutput); // nothing to do
	CHECK(w.Is(State::Running) && w.starts == 2);
}

PICTURE_TEST(StageLostGenerator) { // it has ended by itself: at once, and the player reads whether it had run
	World w;
	w.works = false;
	w.Choose(kProgram);
	w.stage.Turn();
	w.Flip();
	const Grant first = w.made;
	CHECK(first.choice == kProgram && w.Is(State::Starting));
	w.stage.Lost(first);
	CHECK(w.Is(State::Failed) && w.told == "off: it could not start" && !w.stage.Runs() && KeepLog::Count("\"state\":\"failed\"") == 1);
	w.Look(400);
	CHECK(w.HasNothing() && w.Is(State::Failed) && w.starts == 1); // not made again by itself

	w.works = true;
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty());
	w.stage.Lost(first); // the presenter speaks of the one before
	CHECK(w.Is(State::Running) && w.told.empty());
	w.stage.Lost(w.made);
	CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself" && w.notices == 2);
	w.Look(3);
	CHECK(w.HasNothing());

	w.Choose(kProgram); // it has made a picture, and ends before the stage's next look
	w.stage.Turn();
	w.Flip();
	w.stage.Lost(w.made);
	CHECK(w.told == "off: it stopped by itself");
	w.works = false; // chosen again: that one has made none
	w.Flip();
	w.Choose(kProgram);
	w.stage.Turn();
	w.Flip();
	w.stage.Lost(w.made);
	CHECK(w.told == "off: it could not start");
}

PICTURE_TEST(StageLateGenerator) { // it gave no answer in time: a pause, whatever memory there is, and then another one
	const std::string late = "waits: no answer in time. It starts by itself";
	for (const bool guard: {true, false}) {
		World      w(guard);
		const auto comes_back = [&](int looks) { // after so many, or a few more
			CHECK(w.Is(State::Paused, Why::Late) && w.told == late && !w.stage.Runs());
			const int starts = w.starts;
			w.Look(looks - 2);
			CHECK(w.Is(State::Paused, Why::Late) && w.told == late && w.HasNothing() && w.starts == starts);
			w.Look(6); // (the guide buffer goes first)
			return w.Is(State::Running) && w.told.empty() && w.starts == starts + 1;
		};
		w.stall = 3; // (the machine always waits a little for memory: that is not what it is about)
		w.Choose(kProgram);
		w.Look(3);
		CHECK(w.Is(State::Running));
		w.stage.Lost(w.made, Ended::Late);
		CHECK(KeepLog::Count("\"why\":\"late\"") == 1 && w.notices == 1);
		CHECK(comes_back(10 * kLooksASecond));
		w.stage.Lost(w.made, Ended::Late); // each that does not last doubles it
		CHECK(comes_back(20 * kLooksASecond));
		for (int i = 0; i < 4; i++) {
			w.stage.Lost(w.made, Ended::Late);
			w.Look(81 * kLooksASecond);
			CHECK(w.Is(State::Running)); // 80 s at most
		}
		w.stage.Lost(w.made, Ended::Late); // the player does not wait, and it is not made to by what was
		w.Look();
		w.Choose(kProgram);
		w.Look(2);
		CHECK(w.Is(State::Running));
		w.stage.Lost(w.made, Ended::Late); // another generator has nothing to do with it
		w.Choose(kFsr3);
		w.Look(2);
		CHECK(w.Is(State::Running) && w.made.choice == kFsr3);
		w.Look(61 * kLooksASecond);
		w.stage.Lost(w.made, Ended::Late); // it has run for a minute
		CHECK(comes_back(5 * kLooksASecond));
		w.stage.Lost(w.made, Ended::Late);
		w.Look(3);
		w.Choose({}); // off is off
		w.Look(100 * kLooksASecond);
		CHECK(w.Is(State::Off) && w.told.empty() && w.HasNothing());
		w.Choose(kProgram);
		w.Look(2);
		w.stage.Lost(w.made, Ended::ForGood); // it has ended: for good, as ever
		w.Look(100 * kLooksASecond);
		CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself");
	}
	{
		World      w; // a run of a minute does not lengthen the wait, nor shorten one that has grown
		const auto back_after = [&](int sec) {
			w.stage.Lost(w.made, Ended::Late);
			w.Look((sec - 1) * kLooksASecond);
			CHECK(w.Is(State::Paused, Why::Late));
			w.Look(2 * kLooksASecond);
			return w.Is(State::Running);
		};
		w.Choose(kProgram);
		w.Look(61 * kLooksASecond);
		CHECK(back_after(5) && back_after(10));
		w.Look(61 * kLooksASecond);
		CHECK(back_after(10));
		w.Look(121 * kLooksASecond);
		CHECK(back_after(5));
		w.works = false; // a start that hangs for two minutes is no run
		w.stage.Lost(w.made, Ended::Late);
		w.Look(12 * kLooksASecond);
		CHECK(w.Is(State::Starting));
		w.Look(125 * kLooksASecond);
		CHECK(w.Is(State::Starting));
		w.stage.Lost(w.made, Ended::Late);
		w.Look(19 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Late));
	}
	World w; // when its time is over there has to be room
	w.Choose(kProgram);
	w.Look(3);
	w.stage.Lost(w.made, Ended::Late);
	w.Look(2);
	w.free = 100;
	w.Look(5 * kLooksASecond);
	CHECK(w.told == late);
	w.Look(6 * kLooksASecond);
	CHECK(w.Is(State::Paused, Why::Memory) && w.told == std::string("waits: ") + Control::kWaitsForMemory);
	w.free = 5000;
	w.Look(6 * kLooksASecond);
	CHECK(w.Is(State::Running));
	// Something else that comes first is what is read, and does not shorten the wait.
	w.stage.Lost(w.made, Ended::Late);
	w.Look(4 * kLooksASecond);
	w.facts.upscaler_ahead = true;
	w.Look(2);
	CHECK(w.Is(State::Paused, Why::Upscaler));
	w.facts.upscaler_ahead = false;
	w.Look(2);
	CHECK(w.Is(State::Paused, Why::Late));
}

// Its program did not take frames of this size: nobody asks it again until they have another, and the choice stays.
PICTURE_TEST(StageRefusedSize) {
	for (const bool ran: {false, true}) {
		World w;
		w.works = ran;
		w.Choose(kProgram);
		w.Look(2);
		w.stage.Lost(w.made, Ended::Refused);
		const std::string words = "off: it could not be started for this picture size";
		const auto        rows  = Control::FrameGenShortfalls(w.stage.Now(), "MAKO FG", w.stage.Trouble());
		CHECK(w.Is(State::Failed, Why::Frames) && w.told == words && rows.failed && rows.failed->keeps && !rows.waits && w.notices == 1);
		w.Look(400);
		CHECK(w.Is(State::Failed, Why::Frames) && w.told == words && w.starts == 1 && w.HasNothing() && w.notices == 1);
		w.stage.FramesAre({1280, 720}); // smaller ones too: which it takes is not known
		w.works = true;
		w.Look(2);
		CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 2);
		w.stage.Lost(w.made, Ended::Refused);
		w.Look(3);
		w.Choose(kProgram); // or by the player
		w.Look(2);
		CHECK(w.Is(State::Running) && w.starts == 3);
		w.stage.Lost(w.made, Ended::ForGood); // it has ended: that is no matter of frames
		const auto ended = Control::FrameGenShortfalls(w.stage.Now(), "MAKO FG", w.stage.Trouble());
		CHECK(w.Is(State::Failed) && ended.failed && !ended.failed->keeps);
	}
}

PICTURE_TEST(StageShortAtItsEnd) { // short of memory for less than 3 s when it ended for something else: the next run has its own 3 s
	World w;
	w.Choose(kFsr3);
	w.Look(3);
	const long short_of = World::NeedOf(kFsr3) + 40;
	w.free              = short_of;
	w.Look(11);
	CHECK(w.Is(State::Running));
	w.Choose({});
	w.Look(2);
	w.free = 5000;
	w.Choose(kFsr3);
	for (int i = 0; i < 10 && !w.stage.Runs(); i++) w.Look();
	CHECK(w.stage.Runs());
	w.free = short_of; // at its first look
	w.Look(11);
	CHECK(w.Is(State::Running));
	w.Look(2);
	CHECK(w.Is(State::Paused, Why::Memory));
}

// The game has filled the memory since the start (PPSA21564, 2026-12-30: 131 MiB left beside the program, 380 to 427 without it, and 468 is what it is counted at).
// What was only late comes back into the memory that it ran in, and no further.
PICTURE_TEST(StageLateInAFullGame) {
	constexpr long kTakes = 325, kAgain = 328, kEnough = kAgain + Memory::kKeepMiB;
	const auto     late_in_a_full_game = [](World& w) {
        w.program = kTakes;
        w.Choose(kProgram);
        w.Look(3);
        w.free = kTakes + 131;
        w.Look(3);
        CHECK(w.Is(State::Running));
        w.stage.Lost(w.made, Ended::Late);
        w.Look(3);
        CHECK(w.Is(State::Paused, Why::Late) && w.HasNothing());
	};
	{
		World w;
		late_in_a_full_game(w);
		w.free = kEnough - 1; // the game has taken some of it
		w.Look(60 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Memory) && w.HasNothing());
		w.stall = 3; // (a full game always waits a little for memory)
		w.free++;
		w.Look(2);
		CHECK(w.Is(State::Running) && KeepLog::Count("\"need_mib\":328") > 0);
		// It has started. Given back for lack of memory, it is asked for all that it is counted at, and the margin, as ever.
		w.stall = 0;
		w.free  = kTakes + 10;
		w.Look(3);
		CHECK(w.Is(State::Paused, Why::Memory));
		w.free = World::NeedOf(kProgram) + Memory::kKeepMiB + Memory::ReturnRule::kFrameGen.margin_mib - 1;
		w.Look(60 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Memory));
		w.free++;
		w.Look(12 * kLooksASecond);
		CHECK(w.Is(State::Running));
	}
	{
		World w; // one that hangs again at its start gets the same, after its longer wait
		late_in_a_full_game(w);
		w.works = false;
		w.free  = 5000;
		w.Look(12 * kLooksASecond);
		CHECK(w.Is(State::Starting));
		w.stage.Lost(w.made, Ended::Late);
		w.free = kEnough;
		w.Look(18 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Late));
		w.Look(4 * kLooksASecond);
		CHECK(w.Is(State::Starting));
	}
	{
		World w; // chosen again meanwhile, it does not wait, and is no larger than it was
		late_in_a_full_game(w);
		w.free = kEnough;
		w.Choose(kProgram);
		w.Look(2);
		CHECK(w.Is(State::Running));
	}
	{
		World w; // the frames have grown meanwhile: so has it
		late_in_a_full_game(w);
		w.free = kEnough;
		w.stage.FramesAre({5120, 2880});
		w.Look(60 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Memory));
	}
	{
		World      w; // of a generator that is no such program nobody knows what its end gives back: its full count, and the margin once it was refused
		const long need = World::NeedOf(kFsr3);
		w.Choose(kFsr3);
		w.Look(3);
		w.stage.Lost(w.made, Ended::Late);
		w.Look(3);
		w.free = need + Memory::kKeepMiB - 1;
		w.Look(12 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Memory));
		w.free = need + Memory::kKeepMiB + Memory::ReturnRule::kFrameGen.margin_mib - 1;
		w.Look(60 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Memory));
		w.free++;
		w.Look(6 * kLooksASecond);
		CHECK(w.Is(State::Running));
		w.stage.Lost(w.made, Ended::Late);
		w.Look(3);
		w.free = need + Memory::kKeepMiB; // (asked for the first time, it needs no margin)
		w.Look(22 * kLooksASecond);
		CHECK(w.Is(State::Running));
	}
	World w; // another one has nothing to do with it, and then the program's own next start is a first one
	late_in_a_full_game(w);
	w.free = 5000;
	w.Choose(kRuntime);
	w.Look(3);
	CHECK(w.Is(State::Running) && w.made.choice == kRuntime);
	w.Choose({});
	w.Look(4 * kLooksASecond);
	w.free = kEnough;
	w.Choose(kProgram);
	w.Look(60 * kLooksASecond);
	CHECK(w.stage.Now().why == Why::Memory && !w.stage.Runs());
	w.Choose({});
	w.Look();
	World x; // nor when that other one never got its memory
	late_in_a_full_game(x);
	x.free = kEnough;
	x.Choose(kRuntime);
	x.Look(12);
	CHECK(x.stage.Now().why == Why::Memory);
	x.Choose(kProgram);
	x.Look(12 * kLooksASecond);
	CHECK(x.stage.Now().why == Why::Memory && !x.stage.Runs());
}

PICTURE_TEST(StageLeavesNoSecondProgram) { // the last one hangs, and has its memory still
	for (const bool guard: {true, false}) {
		World       w(guard);
		static bool there;
		there = true;
		w.Choose(kProgram);
		w.Look(3);
		w.made.errands->LeaveBehind([] { return there; });
		w.stage.Lost(w.made, Ended::Late);
		w.Look(100 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::LastRun) && w.starts == 1 && w.told == "waits: the images of its last run are still in use");
		w.Choose(kProgram); // nor by the player
		w.Look(100 * kLooksASecond);
		CHECK(w.Is(State::Waiting, Why::LastRun) && w.starts == 1);
		w.Choose(kFsr3); // but for one that is no program
		w.Look(2);
		CHECK(w.Is(State::Running) && w.starts == 2);
		w.Choose(kProgram);
		w.Look(5);
		CHECK(w.starts == 2);
		there = false;
		w.Look(6 * kLooksASecond);
		CHECK(w.Is(State::Running) && w.starts == 3 && w.told.empty());
	}
}

PICTURE_TEST(StageTroubleThatPasses) { // one frame in a format it does not take is no failure
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	for (int i = 0; i < 40; i++) {
		w.stage.Broke("it can't use this game's picture format");
		w.Look(2);
	}
	CHECK(w.Is(State::Running) && w.starts == 1 && w.notices == 0);
	w.works = false; // a menu, without generated pictures: what passed is over
	w.Look(20);
	CHECK(w.Is(State::Running));
	w.stage.Broke("it can't use this game's picture format");
	w.stage.Works(); // its images are made anew
	w.Look(20);
	CHECK(w.Is(State::Running));
}

// Frames of the game's that the generator can make nothing from: it keeps its memory, and the player reads that it waits for as long as they come without a
// picture. Then it goes on, without a start of its own.
PICTURE_TEST(StageFramesOfNoUse) {
	constexpr const char* kFormat = "it can't use this game's picture format";
	World                 w;
	const auto odd = [&](int looks) {
		for (int i = 0; i < looks; i++) w.stage.Unusable(Unfit::Format), w.Look();
	};
	w.Choose(kFsr3);
	w.Look(2);
	for (int i = 0; i < 40; i++) odd(1), w.Look(); // among usual ones that get pictures
	CHECK(w.Is(State::Running) && w.notices == 0);
	w.works = false; // one more among them, and after that none but those: nobody tells it anew because it was told before
	odd(7);
	CHECK(w.Is(State::Running) && w.told.empty());
	odd(2);
	CHECK(w.Is(State::Running, Why::Frames) && w.told == std::string("waits: ") + kFormat && w.notices == 1 && w.stage.Runs());
	odd(4000); // a film
	CHECK(w.Is(State::Running, Why::Frames) && w.starts == 1 && w.kfd.freed == 0 && w.notices == 1);
	w.works = true;
	w.Look();
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 1);

	w.works = false;
	odd(20);
	CHECK(w.Is(State::Running, Why::Frames));
	w.stage.Works(); // its images are made anew
	w.Look();
	CHECK(w.Is(State::Running) && w.told.empty());
	odd(20);
	CHECK(w.Is(State::Running, Why::Frames));
	w.Look(20); // a menu that brings no such frames, and no pictures either: the reason has gone
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 1);
	odd(20);
	w.stage.Broke("it stopped by itself"); // the generator itself
	w.Look(8);
	CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself");
}

// All frames of the game are like that: it gives the memory back in the end, and tries again only when they change their look.
PICTURE_TEST(StageFramesNeverOfUse) {
	World w;
	w.works        = false;
	const auto odd = [&](int looks) {
		for (int i = 0; i < looks; i++) w.stage.Unusable(Unfit::Guides), w.Look();
	};
	w.Choose(kRuntime);
	w.Look(2);
	odd(29 * kLooksASecond);
	CHECK(w.Is(State::Starting, Why::Frames) && w.told == "waits: this game's depth and motion can't be used" && w.stage.Holds());
	odd(2 * kLooksASecond);
	w.Look(3);
	CHECK(w.Is(State::Failed, Why::Frames) && w.told == "off: this game's depth and motion can't be used" && w.HasNothing() && w.starts == 1);
	w.works = true;
	w.stage.FramesAre({2560, 1440});
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 2);
}

// A format that the generator does not take, from the first frame on: everything goes at once, nothing is tried again for such frames, and it comes back by itself for others.
// No failure: the menu would open its dialog, and set the row to Off.
PICTURE_TEST(StageFormatNotTaken) {
	World w;
	w.works = false;
	w.Choose(kRuntime);
	w.Look(2);
	CHECK(w.Is(State::Starting) && w.stage.Holds());
	w.stage.Unusable(Unfit::Format);
	CHECK(w.Is(State::Paused, Why::Format) && w.told == "waits: it can't use this game's picture format" && !w.stage.Runs());
	w.Look(3);
	CHECK(w.HasNothing());
	w.Look(400);
	CHECK(w.Is(State::Paused, Why::Format) && w.HasNothing() && w.starts == 1 && w.notices == 1);
	w.stage.FramesAre({2560, 1440}); // the film is over
	w.works = true;
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 2);
	w.stage.Unusable(Unfit::Format); // and one that has made pictures stays for the frames after it
	w.Look();
	CHECK(w.Is(State::Running) && w.starts == 2);

	w.works = false;
	w.Choose(kFsr3);
	w.Look(2);
	w.stage.Unusable(Unfit::Format);
	w.Look(3);
	CHECK(w.Is(State::Paused, Why::Format) && w.HasNothing() && w.starts == 3);
	w.works = true;
	w.Choose(kRuntime); // another one may take them
	w.Look(2);
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 4);
}

// Pictures that come too late: the player reads that after 2 s, and it goes on for as long as that lasts, for the game's next scene can leave them more time.
PICTURE_TEST(StageTooSlow) {
	World w;
	w.works         = false;
	const auto late = [&](int looks) {
		for (int i = 0; i < looks; i++) w.stage.Unusable(Unfit::TooSlow), w.Look();
	};
	w.Choose(kRuntime);
	w.Look(2);
	late(6);
	CHECK(w.Is(State::Starting) && w.told.empty());
	late(3);
	CHECK(w.Is(State::Starting, Why::TooSlow) && w.told == "waits: it can't keep up" && w.notices == 1 && w.stage.Runs());
	late(60 * kLooksASecond);
	CHECK(w.Is(State::Starting, Why::TooSlow) && w.told == "waits: it can't keep up" && w.notices == 1 && w.starts == 1 && w.kfd.freed == 0);
	w.works = true;
	w.Look();
	CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 1);
}

// Two things are in the way at once: each counts for itself, and the player reads the one that began first until it is over, and then the other.
PICTURE_TEST(StageTwoInTheWay) {
	const auto words = [](Unfit what) { return std::string("waits: ") + Words(what); };
	for (const auto& [first, second]: {std::pair {Unfit::TooSlow, Unfit::Guides}, std::pair {Unfit::Guides, Unfit::TooSlow}, std::pair {Unfit::Guides, Unfit::Format}}) {
		World      w;
		const auto both = [&](int looks, bool one, bool other) {
			for (int i = 0; i < looks; i++) {
				for (int k = 0; k < 3; k++) { // by turns, many a look
					if (one) w.stage.Unusable(first);
					if (other) w.stage.Unusable(second);
				}
				w.Look();
			}
		};
		w.Choose(kRuntime);
		w.Look(2);
		w.works = false;
		both(9, true, true);
		CHECK(w.told == words(first) && w.notices == 1);
		both(60 * kLooksASecond, true, true); // (it has made pictures: nothing ends)
		CHECK(w.Is(State::Running, first == Unfit::TooSlow ? Why::TooSlow : Why::Frames) && w.told == words(first) && w.notices == 1);
		both(9, false, true);
		CHECK(w.Is(State::Running, second == Unfit::TooSlow ? Why::TooSlow : Why::Frames) && w.told == words(second) && w.notices == 2);
		both(9, true, true); // the first is back: now it is the second of the two
		CHECK(w.told == words(second) && w.notices == 2);
		w.works = true;
		w.Look();
		CHECK(w.Is(State::Running) && w.told.empty() && w.starts == 1);
	}
	for (const bool slow_first: {true, false}) { // never a picture: depth and motion end it after their 30 s, whatever is told meanwhile
		World w;
		w.works = false;
		w.Choose(kRuntime);
		w.Look(2);
		for (int i = 0; i < 29 * kLooksASecond; i++) {
			w.stage.Unusable(slow_first ? Unfit::TooSlow : Unfit::Guides);
			w.stage.Unusable(slow_first ? Unfit::Guides : Unfit::TooSlow);
			w.Look();
		}
		CHECK(w.stage.Holds() && w.notices == 1 && w.told == words(slow_first ? Unfit::TooSlow : Unfit::Guides));
		for (int i = 0; i < 2 * kLooksASecond; i++) w.stage.Unusable(Unfit::TooSlow), w.stage.Unusable(Unfit::Guides), w.Look();
		w.Look(3);
		CHECK(w.Is(State::Failed, Why::Frames) && w.told == "off: this game's depth and motion can't be used" && w.HasNothing() && w.starts == 1);
	}
	{
		World w; // a program that ends while something else is told
		w.Choose(kRuntime);
		w.Look(2);
		w.works = false;
		for (int i = 0; i < 9; i++) w.stage.Unusable(Unfit::TooSlow), w.Look();
		w.stage.Lost(w.made);
		CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself");
		w.Look(20);
		CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself" && w.HasNothing());
	}
	for (const Unfit what: {Unfit::TooSlow, Unfit::Guides}) { // one that is only late meanwhile: the player reads that alone, and the next one starts with nothing in its way
		World w;
		w.Choose(kProgram);
		w.Look(2);
		w.works = false;
		for (int i = 0; i < 9; i++) w.stage.Unusable(what), w.Look();
		CHECK(w.told == words(what));
		w.stage.Unusable(what);
		w.stage.Worked();
		w.stage.Lost(w.made, Ended::Late);
		CHECK(w.Is(State::Paused, Why::Late) && w.told == "waits: no answer in time. It starts by itself");
		w.Look(4 * kLooksASecond);
		CHECK(w.Is(State::Paused, Why::Late) && w.told == "waits: no answer in time. It starts by itself" && w.HasNothing());
		w.Look(8 * kLooksASecond); // (10 s: its run was short)
		CHECK(w.Is(State::Starting) && w.told.empty() && w.starts == 2);
	}
	World w; // the generator's own end is told as that, whatever else is in the way
	w.works = false;
	w.Choose(kRuntime);
	w.Look(2);
	for (int i = 0; i < 20; i++) w.stage.Unusable(Unfit::TooSlow), w.stage.Broke("it stopped by itself"), w.Look();
	CHECK(w.Is(State::Failed) && w.told == "off: it stopped by itself");
}

PICTURE_TEST(StageOtherChoices) {
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	const Grant first = w.made;
	const int   reads = w.memory_reads;
	w.chosen          = kFsr3Dynamic;
	w.stage.Choose(kFsr3Dynamic);
	CHECK(!w.stage.Hold(first) && !w.stage.Runs()); // what is allowed is allowed for one choice
	w.stage.Turn();
	CHECK(w.Is(State::Waiting) && w.memory_reads == reads); // it asks only once the last generator is gone
	w.Look(2);
	CHECK(w.Is(State::Running) && w.made.choice == kFsr3Dynamic && w.made.number != first.number && w.kfd.created == 1 && w.kfd.freed == 0); // the guides suit both
	w.Choose(kProgram); // needs none
	w.Look(4);
	CHECK(w.Is(State::Running) && w.made.choice == kProgram && w.kfd.freed == 1);
	w.chosen = kFsr3; // read at a flip, before anybody has told the stage
	w.Look(3);
	CHECK(w.made.choice == kFsr3 && w.kfd.created == 2);
	w.Choose({});
	w.Look(4);
	CHECK(w.Is(State::Off) && w.HasNothing() && w.told.empty() && w.notices == 0);
	w.free = 100; // a larger one that does not fit is refused, and the smaller one is gone all the same: the player chose
	w.Choose(kRuntime);
	w.Look(2);
	CHECK(w.Is(State::Refused, Why::Memory));
}

PICTURE_TEST(StageKeepsTheGuidesForAnotherCadence) { // and does not ask for their memory a second time
	World w;
	w.free = World::NeedOf(kFsr3Dynamic) + Memory::kKeepMiB;
	w.Choose(kFsr3);
	w.Look(2);
	w.Choose(kFsr3Dynamic);
	w.Look(3);
	CHECK(w.Is(State::Running) && w.starts == 2 && w.kfd.created == 1 && w.notices == 0);
}

PICTURE_TEST(StageChoiceDuringAnAnswer) { // the answer is about the choice it was asked for
	World w;
	w.meanwhile = [](World& o) { o.Choose({}); };
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.memory_reads == 1 && w.Is(State::Off) && !w.stage.Runs() && w.HasNothing() && w.told.empty());
	w.free      = 100;
	w.meanwhile = [](World& o) { o.Choose(kProgram); };
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.Is(State::Waiting) && w.told.empty()); // not refused: that has not been asked yet
}

PICTURE_TEST(StageChoiceWhileTheBufferIsMade) { // the memory was asked for the choice before: the new one gets no leave without its own question
	World w;
	w.while_made = [](World& o) { o.Choose(kRuntime); };
	w.Choose(kFsr3);
	w.Look();
	CHECK(w.kfd.created == 1 && w.Is(State::Waiting) && !w.stage.Runs() && w.memory_reads == 1);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.made.choice == kRuntime && w.memory_reads >= 2 && w.starts == 1);
	World off;
	off.while_made = [](World& o) { o.Choose({}); };
	off.Choose(kFsr3);
	off.Look(3);
	CHECK(off.Is(State::Off) && off.starts == 0 && off.HasNothing() && off.kfd.freed == 1);
}

PICTURE_TEST(StageCountsTimeNotTurns) { // whatever wakes the thread, the five seconds of calm are five seconds
	World w;
	w.free = 200;
	w.Choose(kFsr3);
	w.Look();
	w.free = 5000;
	for (int i = 0; i < 49; i++) {
		for (int k = 0; k < 10; k++) w.stage.Turn();
		g_now += 0.1;
	}
	CHECK(w.Is(State::Refused, Why::Settling));
	w.Look(4);
	CHECK(w.stage.Runs());
}

PICTURE_TEST(StageWithoutTheGuard) { // KYTY_FRAMEGEN_MEMORY_GUARD=0: it asks nobody and never gives way to the game; to the upscaler it does
	World w(false);
	w.free = 100;
	w.Choose(kFsr3);
	w.Look(20);
	CHECK(w.Is(State::Running));
	w.facts.upscaler_ahead = w.facts.upscaler_takes = true;
	w.Look(3);
	CHECK(w.Is(State::Paused, Why::Upscaler) && w.HasNothing());
	w.facts = {};
	w.Look(2);
	CHECK(w.Is(State::Running));
}

PICTURE_TEST(StageAlsoGivesBackOtherBuffers) {
	World           w;
	Gpu::LateBuffer copy;
	w.stage.AlsoGivesBack(copy);
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(copy.Make(4096) && w.kfd.created == 2);
	{
		const auto use = copy.Enter();
		w.Choose({});
		w.Look(4);
		CHECK(w.kfd.freed == 0);
	}
	w.Look(3);
	CHECK(w.kfd.freed == 2 && copy.State() == Phase::None && !w.stage.Holds());
}

PICTURE_TEST(StageOnItsThreads) { // RECORD, MARK, PRESENT and a player who cannot decide, with the stage's own thread. For the thread checker.
	static std::atomic<bool> upscaler {false};
	static std::atomic<long> free {5000};
	FakeKfd::Install();
	auto& images = *new RoleImages; // (never destroyed, as in play: the thread goes on)
	auto& stage  = *new Stage({.facts = [] { return Stage::Facts {.upscaler_ahead = upscaler.load(), .upscaler_takes = upscaler.load()}; }, .plan = World::Plan,
	                           .memory = [] { return Memory::SystemMemory {.available = free.load()}; }, .before_guides = [] { return true; }, .changed = [] {}},
	                          images, true);
	static std::atomic<int> chosen {1};
	const auto choice = [] { return chosen.load() == 0 ? Choice {} : chosen.load() == 1 ? kFsr3 : kProgram; };
	std::atomic<bool> end {false};
	std::atomic<int>  frames {0}, starts {0};
	std::thread record([&] {
		uint64_t id = 0;
		while (!end.load()) {
			if (const auto use = stage.GuidesFor(kOutput)) {
				if (const int set = images.sets.Reserve(++id); set >= 0) {
					const uint64_t at = images.Layout().PlaneAt(set, 0);
					images.Buffer().Cpu()[at] = 1;
					images.sets.Record({.seq = id, .set = set, .depth = {.offset = at}}, {});
					images.sets.Complete(set);
					frames++;
				}
				if (images.HasPictures()) images.pictures.End(images.pictures.Begin(), id, {8, 8});
			}
			stage.FlipPassed();
			std::this_thread::sleep_for(std::chrono::microseconds(50));
		}
	});
	std::thread present([&] {
		Grant made;
		while (!end.load()) {
			const Grant g = stage.Allowed(choice());
			if (made.choice.maker != Maker::None && made != g) {
				made = {};
				stage.LetGo();
			}
			if (g.choice.maker != Maker::None && made != g && stage.Hold(g)) {
				made = g;
				starts++;
			}
			GuideFrame f;
			if (made.choice == kFsr3 && images.Take(0, 0, &f)) {
				uint64_t bytes = 0, number = 0;
				if (const int fd = images.File(&bytes, &number); fd >= 0) close(fd);
				CHECK(images.Buffer().Cpu()[f.depth.offset] == 1);
				images.sets.Release(f.set);
				stage.Worked();
			}
			std::this_thread::sleep_for(std::chrono::microseconds(100));
		}
		if (made.choice.maker != Maker::None) stage.LetGo();
	});
	for (int i = 0; i < 40; i++) {
		chosen = i % 3;
		if (i % 5 == 0) stage.Choose(choice());
		upscaler = i % 7 == 6;
		std::this_thread::sleep_for(std::chrono::milliseconds(i % 4 == 0 ? 60 : 15));
	}
	upscaler = false;
	chosen   = 1;
	CHECK(PictureTests::Soon([&] { return stage.Runs(); }) || stage.Now() == (Machine {State::Paused, Why::Settling}) || Asks(stage.Now().state));
	chosen = 0;
	CHECK(PictureTests::Soon([&] { return !stage.Holds() && stage.Now().state == State::Off; }));
	end = true;
	record.join();
	present.join();
	CHECK(frames.load() > 0 && starts.load() > 0 && FakeKfd::The().created == FakeKfd::The().freed);
}
