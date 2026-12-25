// What PRESENT leaves for the stage's thread (errands.h), alone and in the stage: it holds the generator's memory until it is over.
#include "picture/stageWorld.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace StageTests;

PICTURE_TEST(ErrandsOneAfterTheOther) {
	int         woken = 0, steps = 3;
	std::string done;
	Errands     errands {[&] { woken++; }};
	CHECK(errands.Empty());
	errands.Turn();
	auto held = std::shared_ptr<int>(new int, [&](int* p) { // what a step holds goes before the errand counts as over, and not under the lock
		CHECK(!errands.Empty());
		delete p;
	});
	const auto weak = std::weak_ptr(held);
	errands.Add([&, held = std::move(held)] { return --steps == 0 ? (done += "a", true) : false; });
	errands.Add([&] { return done += "b", weak.expired(); }); // (what the first one held is gone before the next begins)
	CHECK(woken == 2 && !errands.Empty() && done.empty());
	errands.Turn();
	errands.Turn();
	CHECK(done.empty() && steps == 1); // a step a turn
	errands.Turn();
	CHECK(done == "ab" && errands.Empty());
}

PICTURE_TEST(ErrandsCanBeAddedMeanwhile) {
	Errands errands {[] {}};
	int     done = 0;
	errands.Add([&] {
		errands.Add([&] { return ++done == 2; });
		return ++done == 1;
	});
	errands.Turn();
	CHECK(done == 2 && errands.Empty());
}

PICTURE_TEST(StageHoldsWhileAnErrandIsLeft) { // the generator has gone from the presenter, and its program still ends: its memory is not back
	World w;
	w.Choose(kProgram);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.made.errands != nullptr && Grant {} == w.stage.Allowed({}));
	bool ended = false;
	w.Choose(kProgram);
	w.Look(2);
	w.made.errands->Add([&] { return ended; });
	const long held  = w.stage.HeldMiB();
	const int  reads = w.memory_reads;
	w.Choose(kFsr3);
	w.Look(20);
	CHECK(held > 0 && w.made.choice.maker == Maker::None && w.stage.Holds() && w.stage.HeldMiB() == held);
	CHECK(w.Is(State::Waiting) && w.memory_reads == reads); // and the next one does not ask before
	ended = true;
	w.Look(2);
	CHECK(w.Is(State::Running) && w.made.choice == kFsr3);
}

PICTURE_TEST(StageWatchesDuringAnErrand) { // a program that starts for a minute does not keep the stage from giving way to the game
	World w;
	w.works = false;
	w.Choose(kProgram);
	w.Look();
	w.Flip();
	int  steps = 0;
	bool left  = false;
	w.made.errands->Add([&] { return steps++, left; });
	w.Look(20);
	CHECK(w.Is(State::Starting) && steps >= 20);
	w.free = w.Taken() + 28;
	w.Look();
	CHECK(w.Is(State::Paused, Why::Memory));
	left = true;
	w.Look(2);
	CHECK(w.HasNothing());
}

PICTURE_TEST(StageDoesErrandsOnItsThread) { // off as well: then nothing else wakes it
	FakeKfd::Install();
	auto& images = *new RoleImages; // (never destroyed, as in play: the thread goes on)
	auto& stage  = *new Stage({.facts = [] { return Stage::Facts {}; }, .plan = World::Plan, .memory = [] { return Memory::SystemMemory {.available = 5000}; },
	                           .before_guides = [] { return true; }, .changed = [] {}},
	                          images, true);
	stage.Choose(kProgram);
	CHECK(PictureTests::Soon([&] { return stage.Runs(); }));
	Errands& errands = *stage.Allowed(kProgram).errands;
	stage.Choose({});
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	std::atomic<int> steps {0};
	std::thread::id  by;
	errands.Add([&] {
		by = std::this_thread::get_id();
		return ++steps == 20;
	});
	const auto since = std::chrono::steady_clock::now();
	errands.WaitForAll();
	CHECK(std::chrono::steady_clock::now() - since < std::chrono::seconds(3)); // (20 steps; at its usual looks it would take 5)
	CHECK(steps == 20 && by != std::this_thread::get_id() && errands.Empty() && !stage.Holds());
}
