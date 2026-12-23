// The guide buffer that does not come back in order (framegen/stage.h, memory/keptForGpu.h): never freed under the GPU, never waited for for ever.
#include "graphics/picture/memory/keptForGpu.h"
#include "picture/stageWorld.h"

using namespace Picture;
using namespace Picture::FrameGen;
using namespace StageTests;
using Phase = Gpu::LateBuffer::Phase;
using PictureTests::KeepLog;

namespace {
bool UpscalerMayStart(const World& w) {
	return Memory::MayTake(Memory::Stage::Upscaler, {.framegen_holds = w.stage.Holds()});
}
// Runs `choice`, loses the end mark of one of its frames, and stops.
void LoseAMark(World& w, const Choice& choice, uint64_t frame) {
	w.Choose(choice);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.made.choice == choice);
	w.images.sets.Lost(w.images.sets.Reserve(frame));
	w.Choose({});
}
} // namespace

PICTURE_TEST(StageBufferTheGpuMayStillWrite) { // commands were given up: nobody knows whether they run, so the buffer is never freed, but used again
	World w;
	LoseAMark(w, kFsr3, 3);
	w.Look(2);
	CHECK(w.stage.Holds() && KeepLog::Count("memory_kept") == 0);
	w.Look(98);
	CHECK(w.kfd.freed == 0 && w.images.State() == Phase::Leaving);
	CHECK(KeepLog::Count("\"given_back\":0,\"held_by\":\"a lost end mark\"") == 1 && KeepLog::Count("\"given_back\"") == 1); // said once, as the next
	CHECK(KeepLog::Count("{\"event\":\"memory_kept\",\"what\":\"frame generation's guide buffer\",\"why\":\"a lost end mark\",\"mib\":236,\"kept\":1}") == 1);
	CHECK(KeepLog::Count("memory_kept") == 1);
	CHECK(UpscalerMayStart(w) && w.stage.HeldMiB() == 0); // nothing comes back any more: nobody waits for it, or counts with it
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.stage.GuidesFor(kOutput) && w.stage.HeldMiB() == World::NeedOf(kFsr3));
}

PICTURE_TEST(StageOfAGameThatFlipsItself) { // no flip comes from the GPU, so nothing proves that it is done: the buffer stays, and serves again
	World w;
	w.gpu_flips = false;
	w.Choose(kFsr3);
	w.Look(2);
	w.Choose({});
	w.Look(29 * kLooksASecond);
	CHECK(w.kfd.freed == 0 && w.stage.Holds() && KeepLog::Count("\"held_by\":\"flips\"") == 1 && KeepLog::Count("memory_kept") == 0);
	w.Look(2 * kLooksASecond);
	CHECK(w.kfd.freed == 0 && !w.stage.Holds() && KeepLog::Count("\"why\":\"flips\"") == 1);
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.stage.GuidesFor(kOutput));
	w.Choose({});
	w.Look(31 * kLooksASecond);
	CHECK(!w.stage.Holds() && KeepLog::Count("memory_kept") == 2);
	w.gpu_flips = true; // a load is over: the buffer goes after all, however long it was kept
	for (int i = 0; i < 3 && w.kfd.freed == 0; i++) w.Look(); // (no look more: the thread sleeps from then on)
	CHECK(w.kfd.freed == 1 && w.HasNothing());
	w.Choose(kFsr3); // and the next one is one like any other
	w.Look(10 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.stage.HeldMiB() == World::NeedOf(kFsr3));
	w.Choose({});
	w.stage.Turn();
	CHECK(!UpscalerMayStart(w));
}

PICTURE_TEST(StageOfABufferThatStays) { // it does not suit the next choice and does not go: that one waits, says for what, and then does without it
	World w;
	w.facts.measuring = true;
	w.Look(2);
	const int queued  = w.images.sets.Reserve(1); // its mark is not even given up
	w.facts.measuring = false;
	w.Choose(kFsr3);
	w.Look(2 * kLooksASecond);
	CHECK(w.Is(State::Waiting) && w.notices == 0);
	w.Look(27 * kLooksASecond);
	CHECK(w.Is(State::Waiting, Why::LastRun) && w.starts == 0 && w.kfd.created == 1 && w.notices == 1 && w.told == "waits: the images of its last run are still in use");
	w.free = World::kGuides + World::NeedOf(kFsr3) + Memory::kKeepMiB - 1; // the kept one is in the way of the new one: that is asked for in full
	w.Look(8 * kLooksASecond);
	CHECK(w.Is(State::Refused, Why::Memory) && w.kfd.created == 1 && KeepLog::Count("\"why\":\"a set in use\"") == 1);
	w.free = 5000;
	w.Look(8 * kLooksASecond);
	CHECK(w.Is(State::Running) && w.kfd.created == 2 && w.kfd.freed == 0 && w.images.HasPictures() && w.stage.HeldMiB() == World::NeedOf(kFsr3));
	CHECK(w.images.sets.At(queued).state == GuideSets::State::Aside);
	w.images.sets.Complete(queued); // the mark comes, after all: the set is free, and no frame of the new buffer's is taken for done
	CHECK(w.images.sets.At(queued).state == GuideSets::State::Free);
	w.stage.Turn();
	CHECK(w.kfd.freed == 1 && w.kfd.freed_handle == 1 && w.Is(State::Running) && KeepLog::Count("\"of\":\"one that was kept\"") == 1); // and with it the old buffer
	w.Choose({});
	w.Look(3);
	CHECK(w.kfd.freed == 2 && !w.stage.Holds() && w.images.State() == Phase::None); // the new one goes as always
}

// A load without a flip for more than 30 s, in which the player chooses another generator whose guides have more lines: the old buffer is out of the way of the
// new one, and goes when the load is over. With it goes what is freed with it (the copy of the HDR HUD).
PICTURE_TEST(StageKeptOverALoad) {
	for (const bool turned_off: {false, true}) {
		World w;
		World::runtime_lines = 1080;
		Gpu::LateBuffer other;
		w.stage.AlsoGivesBack(other);
		w.Choose(kFsr3);
		w.Look(2);
		CHECK(w.Is(State::Running) && other.Make(4096) && w.kfd.created == 2);
		w.gpu_flips = false;
		w.Choose(kRuntime);
		w.Look(40 * kLooksASecond);
		CHECK(w.Is(State::Running) && w.kfd.created == 3 && w.kfd.freed == 0 && other.State() == Phase::None && KeepLog::Count("memory_kept") == 1);
		if (turned_off) w.Choose({});
		w.Look(8);
		CHECK(w.kfd.freed == 0);
		for (int i = 0; i < 15; i++) w.stage.FlipPassed();
		w.stage.Turn();
		CHECK(w.kfd.freed == 0); // the GPU can still be at commands written before the old buffer was closed
		w.gpu_flips = true;
		w.Look(turned_off ? 3 : 1);
		CHECK(w.kfd.freed == (turned_off ? 3 : 2) && (turned_off ? !w.stage.Holds() : w.Is(State::Running)));
		// The same can happen again: it does not count as stuck twice.
		if (turned_off) continue;
		w.gpu_flips = false;
		w.Choose(kFsr3);
		w.Look(40 * kLooksASecond);
		CHECK(w.Is(State::Running) && w.kfd.created == 4);
	}
}

// One whose mark was given up stays, however many flips come: nothing proves that its commands will not run any more.
PICTURE_TEST(StageKeptForGood) {
	for (const bool lost_later: {false, true}) {
		World w;
		World::runtime_lines = 1080;
		w.Choose(kFsr3);
		w.Look(2);
		const int set = w.images.sets.Reserve(7);
		if (!lost_later) w.images.sets.Lost(set);
		w.Choose(kRuntime);
		w.Look(40 * kLooksASecond);
		CHECK(w.Is(State::Running) && w.kfd.created == 2);
		if (lost_later) w.images.sets.Lost(set);
		w.Look(100 * kLooksASecond);
		CHECK(w.kfd.freed == 0 && w.Is(State::Running) && !w.images.sets.HasLost());
		w.Choose({});
		w.Look(3);
		CHECK(w.kfd.freed == 1 && w.kfd.freed_handle == 2 && !w.stage.Holds());
	}
}

PICTURE_TEST(StageStuckTwice) { // as an upscaler (session.h, GpuStuckTwice): a third buffer is not made, the player reads what helps
	World w;
	World::runtime_lines = 1080;
	LoseAMark(w, kFsr3, 3);
	w.Look(4 * kLooksASecond);
	LoseAMark(w, kRuntime, 4); // its guides have more lines: a buffer of its own
	CHECK(w.kfd.created == 2);
	w.Look(4 * kLooksASecond);
	CHECK(KeepLog::Count("memory_kept") == 2 && KeepLog::Count("\"kept\":2}") == 1 && UpscalerMayStart(w));
	w.Choose(kFsr3);
	w.Look(400);
	CHECK(w.Is(State::Waiting, Why::Stuck) && w.kfd.created == 2 && w.told == "waits: frame generation got stuck twice. Restart the game to use it again");
	CHECK(w.notices == 1);
	w.Choose(kProgram); // needs no guides
	w.Look(2);
	CHECK(w.Is(State::Running));
	w.Choose(kRuntime); // the kept one suits this
	w.Look(4);
	CHECK(w.Is(State::Running) && w.kfd.created == 2 && w.kfd.freed == 0 && w.told.empty());
}
