// Frame generation as a stage (stage.h): when it asks for memory, what it does with the answer, and that everything comes back.
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/memory/order.h"
#include "picture/guideWorld.h"

#include <atomic>
#include <map>
#include <thread>
#include <unistd.h>

using namespace Picture;
using namespace Picture::FrameGen;
using Phase = Gpu::LateBuffer::Phase;
using PictureTests::FakeKfd;
using PictureTests::KeepLog;

namespace {
constexpr Size   kOutput {3840, 2160};
constexpr Choice kFsr3 {Maker::Fsr3}, kFsr3Dynamic {Maker::Fsr3, true}, kRuntime {Maker::Mako, false, 0}, kProgram {Maker::Mako, false, 1};
constexpr int    kLooksASecond = 4;

double g_now = 0;

// The machine round the stage: what is free, whom it asks, and the presenter with one generator.
struct World {
	inline static World* the = nullptr;
	KeepLog      log;
	FakeKfd&     kfd = FakeKfd::Install();
	RoleImages   images;
	Stage::Facts facts;
	bool         control   = true;
	long         free      = 5000; // MiB without what the stage has taken
	double       stall     = 0;
	int          memory_reads = 0, notices = 0;
	std::string  told; // the row of the menu that is not as asked
	Choice       chosen;
	Grant        made; // the presenter's generator
	bool         works = true, gpu_flips = true;
	int          starts = 0;
	void (*meanwhile)(World&) = nullptr; // what another thread does while the memory is read, once
	void (*while_made)(World&) = nullptr; // the same, while the guide buffer is made
	Stage        stage;

	explicit World(bool guard = true)
	    : stage({.facts = [] { return the->facts; }, .plan = Plan, .memory = [] { return the->Reads(); }, .before_guides = [] { return the->BeforeGuides(); },
	             .changed = [] { the->Told(); }, .own_thread = false},
	            images, guard) {
		the           = this;
		runtime_lines = 720;
		g_now += 1000;
		MonoSetSource([] { return g_now; });
	}
	~World() { MonoSetSource(nullptr); }

	inline static uint32_t runtime_lines = 720; // KYTY_MAKO_FG_GUIDE_LINES
	static Stage::Plan Plan(const Choice& c, Size output) {
		Stage::Plan p;
		if (c != kProgram) {
			p.guides = GuideAsk {.render = {3840, 2160}, .lines = c == kRuntime ? runtime_lines : 720, .sets = kSets, .planes = 2,
			                     .without_hud = c.maker != Maker::None ? output : Size {}};
		}
		p.generator = {.choice = c, .program = c == kProgram, .output = output, .without_hud = true};
		return p;
	}
	[[nodiscard]] static long NeedOf(const Choice& c) {
		const auto p = Plan(c, kOutput);
		auto       g = p.generator;
		if (p.guides) g.guides = LayOutGuides(*p.guides).plane;
		return GeneratorMiB(g) + (p.guides ? kGuides : 0);
	}
	static constexpr long kGuides = 236; // as on the board: 235 and a bit

	[[nodiscard]] long Taken() const {
		return (kfd.created - kfd.freed) * kGuides + (made.choice.maker != Maker::None ? NeedOf(made.choice) - (made.choice != kProgram ? kGuides : 0) : 0);
	}
	Memory::SystemMemory Reads() {
		memory_reads++;
		if (meanwhile != nullptr) std::exchange(meanwhile, nullptr)(*this);
		return {.available = std::max(0L, free - Taken()), .stall = stall, .gpu = 5000, .gpu_limit = 14336};
	}
	bool BeforeGuides() {
		if (while_made != nullptr) std::exchange(while_made, nullptr)(*this);
		return control;
	}
	void Told() {
		const auto  rows = Control::FrameGenShortfalls(stage.Now(), "FG", stage.Trouble());
		std::string now  = rows.failed ? "off: " + rows.failed->why : rows.waits ? "waits: " + rows.waits->why : "";
		if (now != told && !now.empty()) notices++; // (the store tells the player only what is new)
		told = std::move(now);
	}
	// A flip: the presenter does as it is allowed to, and the GPU passes it.
	void Flip() {
		const Grant g = stage.Allowed(chosen);
		if (made.choice.maker != Maker::None && made != g) {
			made = {};
			stage.LetGo();
		}
		if (g.choice.maker != Maker::None && made != g && stage.Hold(g)) {
			made = g;
			starts++;
		}
		if (made.choice.maker != Maker::None && works) stage.Worked();
		if (gpu_flips) stage.FlipPassed();
	}
	// A quarter of a second: 15 flips, frames with guides, and one look.
	void Look(int n = 1, int flips = 15) {
		for (int k = 0; k < n; k++) {
			for (int i = 0; i < flips; i++) Flip();
			(void)stage.GuidesFor(kOutput);
			g_now += 0.25;
			stage.Turn();
		}
	}
	void Choose(const Choice& c) {
		chosen = c;
		stage.Choose(c);
	}
	[[nodiscard]] bool Is(State s, Why w = Why::None) const { return stage.Now() == Machine {s, w}; }
	[[nodiscard]] bool HasNothing() const { return kfd.created == kfd.freed && made.choice.maker == Maker::None && !stage.Holds() && !stage.Runs(); }
};
} // namespace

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
			w.free = need + Memory::kKeepMiB - 1 + (i == 0 ? 0 : above + i % 7);
			w.Look();
		}
		CHECK(w.starts == 1 && w.Is(State::Paused, Why::Memory) && w.HasNothing() && w.notices == 1);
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

	w.facts.upscaler_ahead = true; // another upscaler is chosen: it waits until frame generation has given way, all of it
	w.stage.Turn();
	CHECK(w.Is(State::Paused, Why::Upscaler) && !Memory::MayTake(Memory::Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = w.stage.Holds()}));
	w.Look(3);
	CHECK(w.HasNothing() && Memory::MayTake(Memory::Stage::Upscaler, {.upscaler_ahead = true, .framegen_holds = w.stage.Holds()}));
	w.free                 = 400; // it leaves too little
	w.facts.upscaler_ahead = false;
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

PICTURE_TEST(StageBufferTheGpuMayStillWrite) { // commands were given up: nobody knows whether they run, so the buffer is never freed, but used again
	World w;
	w.Choose(kFsr3);
	w.Look(2);
	w.images.sets.Lost(w.images.sets.Reserve(3));
	w.Choose({});
	w.Look(100);
	CHECK(w.kfd.freed == 0 && w.images.State() == Phase::Leaving);
	CHECK(KeepLog::Count("\"given_back\":0,\"held_by\":\"a lost end mark\"") == 1 && KeepLog::Count("\"given_back\"") == 1); // said once
	w.free = 5000;
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.stage.GuidesFor(kOutput));
}

PICTURE_TEST(StageOfAGameThatFlipsItself) { // no flip comes from the GPU, so nothing proves that it is done: the buffer stays, and serves again
	World w;
	w.gpu_flips = false;
	w.Choose(kFsr3);
	w.Look(2);
	w.Choose({});
	w.Look(40);
	CHECK(w.kfd.freed == 0 && w.stage.Holds() && KeepLog::Count("\"held_by\":\"flips\"") == 1);
	w.Choose(kFsr3);
	w.Look(2);
	CHECK(w.Is(State::Running) && w.kfd.created == 1 && w.stage.GuidesFor(kOutput));
}

PICTURE_TEST(StageWithoutTheGuard) { // KYTY_FRAMEGEN_MEMORY_GUARD=0: it asks nobody and never gives way to the game; to the upscaler it does
	World w(false);
	w.free = 100;
	w.Choose(kFsr3);
	w.Look(20);
	CHECK(w.Is(State::Running));
	w.facts.upscaler_ahead = true;
	w.Look(3);
	CHECK(w.Is(State::Paused, Why::Upscaler) && w.HasNothing());
	w.facts.upscaler_ahead = false;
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

PICTURE_TEST(StageOnItsThreads) { // RECORD, MARK, PRESENT and a player who cannot decide, with the stage's own thread. For the thread checker.
	static std::atomic<bool> upscaler {false};
	static std::atomic<long> free {5000};
	FakeKfd::Install();
	auto& images = *new RoleImages; // (never destroyed, as in play: the thread goes on)
	auto& stage  = *new Stage({.facts = [] { return Stage::Facts {.upscaler_ahead = upscaler.load()}; }, .plan = World::Plan,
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
