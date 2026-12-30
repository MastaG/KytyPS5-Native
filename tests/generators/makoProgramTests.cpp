// MAKO FG's own program as a generator, against a stand-in for that program (standInProgram.h): in ordinary play, and when the program
// refuses or ends. What Kyty shares with it is three images of the frame's size, 96 MiB at 4K.
#include "generators/makoWorld.h"
#include "generators/standInProgram.h"
#include "graphics/picture/framegen/mako/answerWaits.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/hostProcess.h"
#include "picture/check.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>

#include <sys/resource.h>

using GeneratorTests::MakoWorld;
using Picture::FrameGen::Ended;
using Picture::FrameGen::Mako::HostProcess;

namespace {

void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}

template <class Condition>
void Until(Condition condition) {
	for (int ms = 0; !condition(); ms++) {
		CHECK(ms < 5000);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

struct Time { // for what the program is given: stands still until a test moves it
	Time() {
		now = 1000;
		Picture::MonoSetSource([] { return now.load(); });
	}
	~Time() { Picture::MonoSetSource(nullptr); }
	inline static std::atomic<double> now {0};
};

// Failed, and nothing held once the presenter has let go of it, which it does at its next flip or vblank.
void CheckOff(MakoWorld& w) {
	CHECK(w.Get().Failed() && !w.Get().Ready());
	w.Drop();
	if (FakeVulkan::Living() != 0) std::fprintf(stderr, "left: %s\n", FakeVulkan::Inventory().c_str());
	CHECK(FakeVulkan::Living() == 0 && StandInProgram::Ended());
	CheckRules();
}

} // namespace

PICTURE_TEST(MakoProgramRuns) {
	StandInProgram::Prepare({});
	{
		MakoWorld w(MakoWorld::OwnProgram {});
		CHECK(!w.Fixed() && w.Fixed() && w.Fixed());
		w.Pause();
		CHECK(!w.Fixed() && w.Fixed());
		w.size = {2560, 1440}; // (another context)
		CHECK(!w.Fixed() && w.Fixed());
		w.format = vk::Format::eR8G8B8A8Unorm;
		CHECK(!w.Fixed() && w.Fixed() && !w.Get().Failed());
	}
	CHECK(FakeVulkan::Living() == 0);
	CheckRules();
}

// Without memory for a context the program refuses it, the usual case on a full board. Nobody waits until it has cleared up.
PICTURE_TEST(MakoProgramRefusesAContext) {
	Time time; // (none goes by)
	StandInProgram::Prepare({.refuse_open = "no memory", .slow_to_close = true});
	MakoWorld w(MakoWorld::OwnProgram {});
	CHECK(!w.Fixed());
	CheckOff(w);
	CHECK(!StandInProgram::Waited());
}

PICTURE_TEST(MakoProgramRefusesAFrame) {
	for (const int at: {1, 2, 3}) {
		StandInProgram::Prepare({.refuse_at = at});
		MakoWorld w(MakoWorld::OwnProgram {});
		for (int i = 1; i <= at; i++) CHECK(w.Fixed() == (i > 1 && i < at));
		CheckOff(w);
	}
}

// It ends in place of an answer.
PICTURE_TEST(MakoProgramEndsAtAFrame) {
	for (const int at: {1, 2, 3}) {
		StandInProgram::Prepare({.end_at = at});
		MakoWorld w(MakoWorld::OwnProgram {});
		for (int i = 1; i <= at; i++) CHECK(w.Fixed() == (i > 1 && i < at));
		CheckOff(w);
	}
}

// It ends right after its answer, before the presenter goes on: nobody will signal the frame the answer promises, so nothing may wait for it.
// (3 and not 2: with a frame before it, it can be seen here when the timeline has been released.)
PICTURE_TEST(MakoProgramEndsWithItsAnswer) {
	for (const int at: {1, 3}) {
		MakoWorld         w(MakoWorld::OwnProgram {});
		std::atomic<bool> seen {false};
		StandInProgram::Prepare({.end_at = at, .then_answer = [&] {
			                         Until([&] { return w.Get().Failed() && (at == 1 || FakeVulkan::TimelineLeft()); });
			                         seen = true;
		                         }});
		for (int i = 1; i <= at; i++) CHECK(w.Fixed() == (i > 1 && i < at));
		Until([&] { return seen.load(); });
		CheckOff(w);
	}
}

// It ends while the presenter submits the real frame's copy.
PICTURE_TEST(MakoProgramEndsBeforeItIsAsked) {
	StandInProgram::Prepare({});
	MakoWorld w(MakoWorld::OwnProgram {});
	CHECK(!w.Fixed() && w.Fixed());
	w.after_input = [&] {
		StandInProgram::End();
		Until([&] { return w.Get().Failed(); });
	};
	CHECK(!w.Fixed());
	CheckOff(w);
}

// The process has no file descriptor left while the watch over the program starts.
PICTURE_TEST(MakoProgramCanAlwaysBeLeft) {
	StandInProgram::Prepare({});
	const Picture::FrameGen::Mako::ProgramSettings settings {.host = "stand-in"};
	HostProcess                                    host(settings);
	HostProcess::GpuIds                            gpu {};
	std::string                                    why;
	std::atomic<bool>                              told {false};
	FakeVulkan::Uuids(gpu.device, gpu.driver);
	Until([&] { return host.Start(gpu, &why) == Picture::FrameGen::Mako::Progress::Done; });
	rlimit files {}, none {};
	CHECK(getrlimit(RLIMIT_NOFILE, &files) == 0);
	none = {.rlim_cur = 3, .rlim_max = files.rlim_max}; // (0 to 2 are open; poll wants as many as it is given)
	CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0);
	host.Watch([&] { told = true; }, [] {});
	CHECK(setrlimit(RLIMIT_NOFILE, &files) == 0);
	auto stopped = std::async(std::launch::async, [&] { host.Stop(); });
	CHECK(stopped.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
	CHECK(StandInProgram::Ended() && !told);
	StandInProgram::Leave();
}

// ---- What takes long is done where the stage's thread does errands: PRESENT makes the generator, gives it frames and leaves it meanwhile.

namespace {
// How long the calling thread has been ready to run and was not let: a busy machine's doing, and not that of what it calls. 0 where the kernel does not say.
double KeptWaiting() {
	double running_ns = 0, waiting_ns = 0;
	if (std::FILE* f = std::fopen("/proc/thread-self/schedstat", "r")) {
		if (std::fscanf(f, "%lf %lf", &running_ns, &waiting_ns) != 2) waiting_ns = 0;
		std::fclose(f);
	}
	return waiting_ns / 1e9;
}
double Took(const std::function<void()>& call, double* real = nullptr) { // seconds without that; `real`: with it
	const double kept  = KeptWaiting();
	const auto   since = std::chrono::steady_clock::now();
	call();
	const double all = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
	if (real != nullptr) *real = all;
	return all - (KeptWaiting() - kept);
}
void AtOnce(const std::function<void()>& call) { CHECK(Took(call) < 0.2); } // (some checkers make it slow)
} // namespace

PICTURE_TEST(MakoProgramStartsAsAnErrand) {
	StandInProgram::Prepare({});
	MakoWorld w(MakoWorld::OwnProgram {});
	w.at_once = true;
	CHECK(!w.Get().Ready() && !w.Get().Failed() && !w.Fixed() && FakeVulkan::Calls() == 0);
	w.Settle();
	const long started = FakeVulkan::Calls();
	CHECK(w.Get().Ready() && !w.Fixed() && !w.Get().Ready() && FakeVulkan::Calls() == started); // a frame, and so a context to open
	w.Settle();
	CHECK(w.Get().Ready() && FakeVulkan::Living("Image") == 3 && !w.Fixed() && w.Fixed() && FakeVulkan::Living("Image") == 3);
	w.size = {2560, 1440};
	CHECK(!w.Fixed() && !w.Get().Ready() && FakeVulkan::Living("Image") == 3); // the old images are not freed here either
	w.Settle();
	CHECK(w.Get().Ready() && FakeVulkan::Living("Image") == 3 && !w.Fixed() && w.Fixed());
}

// It answers nothing at some point of its start. Kyty gives up when its time is over; a player who leaves it before does not wait.
PICTURE_TEST(MakoProgramThatDoesNotStart) {
	using StandInProgram::Mute;
	const struct {
		StandInProgram::Behaviour how;
		double                    given;
		bool                      late;
	} cases[] = {{{.in_front = true}, 10, true}, {{.mute = Mute::Hello}, 120, false}, {{.mute = Mute::Open}, 120, true}};
	for (const auto& c: cases) {
		for (const bool leave: {false, true}) {
			Time time;
			StandInProgram::Prepare(c.how);
			MakoWorld w(MakoWorld::OwnProgram {.patient = true});
			w.at_once = true;
			if (c.how.mute == Mute::Open) {
				w.Settle();
				AtOnce([&] { CHECK(!w.Fixed()); });
			}
			w.Turns(20);
			AtOnce([&] { CHECK(!w.Get().Ready() && !w.Get().Failed() && !w.Fixed()); });
			if (leave) {
				AtOnce([&] { w.Drop(); });
			} else {
				Time::now += c.given - 1;
				w.Turns(20);
				CHECK(!w.Get().Failed());
				Time::now += 2;
				w.Turns(20);
				CHECK((w.Get().HowEnded() == Ended::Late) == c.late);
				CheckOff(w);
			}
			CHECK(StandInProgram::Ended() && StandInProgram::Killed() == c.how.in_front && FakeVulkan::Living() == 0);
		}
	}
}

// It does not close its context: at another size, or at the end. It gets its 3 s from the stage's thread, and PRESENT goes on.
PICTURE_TEST(MakoProgramSlowToClose) {
	for (const bool at_the_end: {false, true}) {
		Time time;
		StandInProgram::Prepare({.slow_to_close = true});
		MakoWorld w(MakoWorld::OwnProgram {});
		CHECK(!w.Fixed());
		Time::now += 0.03;
		CHECK(w.Fixed());
		w.at_once = true;
		if (at_the_end) {
			AtOnce([&] { w.Leave(); });
		} else {
			w.size = {2560, 1440};
			AtOnce([&] { CHECK(!w.Fixed() && !w.Get().Ready()); });
		}
		w.Turns(20);
		CHECK(FakeVulkan::Living("Image") == 3 && !w.Settled());
		Time::now += 3.5;
		w.Turns(3);
		CHECK(FakeVulkan::Living("Image") == 0); // no other context is opened with one that did not
		if (!at_the_end) CheckOff(w);
		CHECK(w.Settled() && FakeVulkan::Living() == 0);
	}
}

// The end comes while the GPU has yet to do PRESENT's last work with the shared images: they stay until it has.
PICTURE_TEST(MakoProgramEndsAfterTheGpu) {
	StandInProgram::Prepare({});
	MakoWorld w(MakoWorld::OwnProgram {});
	CHECK(!w.Fixed() && w.Fixed());
	auto& books   = GeneratorTests::TheBooks();
	books.behind  = 100;
	books.goes_on = false;
	books.done    = 0;
	w.Leave();
	w.Turns(20);
	CHECK(!w.Settled() && FakeVulkan::Living("Image") == 3 && books.waits.empty());
	books.done = books.tick.load();
	w.Turns(1);
	CHECK(w.Settled() && FakeVulkan::Living() == 0 && books.waits.empty());
}

// ---- For each frame PRESENT waits for the program's answer, but not for long.

namespace {
struct Gate { // the program stands before it until the test lets it through
	void Open() {
		std::lock_guard lock(mutex);
		open = true;
		opened.notify_all();
	}
	void Pass() {
		std::unique_lock lock(mutex);
		opened.wait(lock, [&] { return open; });
	}
	std::mutex              mutex;
	std::condition_variable opened;
	bool                    open = false;
};
} // namespace

PICTURE_TEST(MakoProgramAnswersLate) {
	Gate answer, frame;
	StandInProgram::Prepare({.before_answer = [&](int n, bool) { return n == 3 ? answer.Pass() : void(); },
	                         .before_signal = [&](int n) { return n == 3 ? frame.Pass() : void(); }});
	MakoWorld w(MakoWorld::OwnProgram {});
	CHECK(!w.Fixed() && w.Fixed());
	w.at_once         = true;
	double       real = 0;
	const double once = Took([&] { CHECK(!w.Fixed()); }, &real);
	CHECK(real > 0.09 && once < 0.6);
	const auto given = GeneratorTests::TheBooks().frame;
	const auto alone = [&] { // the game's frames, and nobody waits
		AtOnce([&] {
			for (int i = 0; i < 20; i++) CHECK(!w.Fixed());
		});
		w.Turns(5);
		return !w.Get().Ready() && !w.Get().Failed() && GeneratorTests::TheBooks().frame == given;
	};
	CHECK(alone() && alone());
	answer.Open();
	w.Turns(20);
	CHECK(alone()); // the frame it speaks of is not there: the program still reads the last two
	frame.Open();
	Until([&] { return w.Turns(1), w.Get().Ready(); });
	CHECK(!w.Fixed() && w.Fixed() && w.Fixed()); // from a new history
	CheckRules();
}

PICTURE_TEST(MakoProgramHangs) { // at the start of a history, at a frame, or before it has made one it has promised; the player leaves it, or not
	for (const int at: {1, 2, 3}) {
		for (const bool leave: {false, true}) {
			Time time;
			Gate gate;
			if (at == 3) {
				StandInProgram::Prepare({.before_answer = [](int n, bool) { std::this_thread::sleep_for(std::chrono::milliseconds(n == 2 ? 200 : 0)); },
				                         .before_signal = [&](int) { gate.Pass(); }});
			} else {
				StandInProgram::Prepare({.before_answer = [&](int n, bool) { return n == at ? gate.Pass() : void(); }});
			}
			MakoWorld    w(MakoWorld::OwnProgram {});
			const double all = Took([&] {
				w.Settle();
				w.at_once = at == 1;
				CHECK(!w.Fixed()); // the context is opened, and but for the first case a history begun
				w.Settle();
				w.at_once = true;
				Time::now += 0.03;
				CHECK(!w.Fixed());
			});
			CHECK(all < 1);
			if (leave) AtOnce([&] { w.Leave(); });
			w.Turns(1);
			Time::now += 2.9;
			w.Turns(300);
			if (!leave) CHECK(!w.Get().Failed());
			CHECK(!w.Settled() && FakeVulkan::Living("Image") == 3);
			Time::now += 0.2;
			w.Turns(5);
			if (!leave) CHECK(w.Get().Failed());
			if (!leave) AtOnce([&] { w.Leave(); });
			w.Turns(5);
			CHECK(w.Settled() && FakeVulkan::Living() == 0);
			gate.Open();
			CHECK(StandInProgram::Ended());
			CheckRules();
		}
	}
}

PICTURE_TEST(MakoProgramBreaksAPromise) { // it answered in time, PRESENT's queue waits for the frame, and nobody asks the program for another
	StandInProgram::Prepare({.promises_at = 3});
	MakoWorld w(MakoWorld::OwnProgram {.patient = true});
	CHECK(!w.Fixed() && w.Fixed() && w.Fixed());
	const auto since = std::chrono::steady_clock::now();
	CHECK(!FakeVulkan::AllSignalled() && !w.Get().Failed());
	Until([] { return FakeVulkan::AllSignalled(); });
	const auto stood = std::chrono::steady_clock::now() - since;
	CHECK(stood > std::chrono::milliseconds(2400) && stood < std::chrono::milliseconds(4500));
	CHECK((w.Get().HowEnded() == Ended::Late));
	CheckOff(w);
}

// Some of its answers take longer than PRESENT waits. After three of them without a frame answered in time it is given up, however quickly it takes
// a history's first input, which makes it no work and comes after every late answer. Or when the waits have taken too much of the last seconds: the frames
// between them do not help it then, nor that no answer was late.
PICTURE_TEST(MakoProgramCrawls) {
	struct Result {
		bool failed;
		int  late, made;
	};
	const auto play = [](bool (*is_late)(int, bool), int ms = 200) {
		std::atomic<int> late {0};
		StandInProgram::Prepare({.before_answer = [&late, is_late, ms](int n, bool prime) {
			if (!is_late(n, prime)) return;
			late++;
			std::this_thread::sleep_for(std::chrono::milliseconds(ms));
		}});
		MakoWorld w(MakoWorld::OwnProgram {});
		int       made = 0;
		for (int i = 0; i < 40 && !w.Get().Failed(); i++) made += w.Fixed() ? 1 : 0;
		const bool failed = w.Get().Failed();
		w.Drop();
		return Result {failed, late, made};
	};
	const auto always = play([](int, bool) { return true; });
	CHECK(always.failed && always.late == 3 && always.made == 0);
	const auto at_frames = play([](int, bool prime) { return !prime; });
	CHECK(at_frames.failed && at_frames.late == 3 && at_frames.made == 0);
	const auto at_some_primes = play([](int n, bool) { return n % 3 != 0; }); // (it never comes to a frame)
	CHECK(at_some_primes.failed && at_some_primes.late == 3 && at_some_primes.made == 0);
	const auto twice_and_not_again = play([](int n, bool) { return n % 5 == 2 || n % 5 == 4; }); // prime, late, prime, late, prime, a frame in time
	CHECK(twice_and_not_again.failed && twice_and_not_again.late == 5 && twice_and_not_again.made >= 1);
	const auto just_in_time = play([](int, bool) { return true; }, 60);
	CHECK(just_in_time.failed && just_in_time.late >= 8 && just_in_time.late <= 10 && just_in_time.made == just_in_time.late - 2);
	const auto quick_enough = play([](int, bool) { return true; }, 5);
	CHECK(!quick_enough.failed && quick_enough.made == 39);
}

// Which ends say nothing against another try, with KYTY_MAKO_FG_PATIENCE. Without it none does.
PICTURE_TEST(MakoProgramOnlyLate) {
	const auto ends = [](StandInProgram::Behaviour how, bool patient) { // 0: not; 1: for good; 2: only late; 3: it refused the size
		StandInProgram::Prepare(std::move(how));
		MakoWorld w(MakoWorld::OwnProgram {.patient = patient});
		for (int i = 0; i < 12 && !w.Get().Failed(); i++) (void)w.Fixed();
		const int end = !w.Get().Failed() ? 0 : w.Get().HowEnded() == Ended::Late ? 2 : w.Get().HowEnded() == Ended::Refused ? 3 : 1;
		w.Drop();
		return end;
	};
	const auto slow = [](int ms) { return StandInProgram::Behaviour {.before_answer = [ms](int, bool) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }}; };
	CHECK(ends(slow(150), true) == 2 && ends(slow(150), false) == 1); // three late answers
	CHECK(ends(slow(80), true) == 2 && ends(slow(80), false) == 1);   // all in time, and the game held up
	CHECK(ends({.refuse_at = 3}, true) == 1 && ends({.end_at = 3}, true) == 1 && ends({.refuse_open = "no memory"}, true) == 3);
	CHECK(ends({.refuse_at = 3, .before_answer = [](int n, bool) { std::this_thread::sleep_for(std::chrono::milliseconds(n == 3 ? 150 : 0)); }}, true) == 1); // a refusal that comes late is one
	CHECK(ends({.refuse_at = 3}, false) == 1 && ends({.refuse_open = "no memory"}, false) == 1);
}

// The clock ran on while Kyty itself did not run: what was waited for is not to blame.
PICTURE_TEST(MakoProgramAfterAStandstill) {
	Time                time;
	std::atomic<double> goes_by {0.9};
	StandInProgram::Prepare({.before_answer = [&](int, bool) {
		std::this_thread::sleep_for(std::chrono::milliseconds(30)); // (PRESENT waits by now)
		Time::now += goes_by;
		std::this_thread::sleep_for(std::chrono::milliseconds(250)); // (so much longer than PRESENT's wait that a busy machine does not turn it round)
	}});
	MakoWorld w(MakoWorld::OwnProgram {.patient = true});
	for (int i = 0; i < 4; i++) CHECK(!w.Fixed() && !w.Get().Failed()); // (each asks twice: again once the late answer is there)
	goes_by = 0.1; // it alone was late
	CHECK(!w.Fixed() && !w.Get().Failed() && !w.Fixed());
	CHECK(w.Get().Failed() && (w.Get().HowEnded() == Ended::Late));
	CheckOff(w);
}

// The stage's thread waits 3 s for a late answer, and as long once more when most of that was a standstill. A program that has not gone by the end is known to be there.
PICTURE_TEST(MakoProgramGetsItsTimeOnceMore) {
	for (const bool patient: {true, false}) {
		for (const bool stands: {true, false}) {
			Time time;
			Gate gate;
			StandInProgram::Prepare({.before_answer = [&](int n, bool) { return n == 3 ? gate.Pass() : void(); }});
			MakoWorld w(MakoWorld::OwnProgram {.patient = patient});
			CHECK(!w.Fixed());
			Time::now += 0.03;
			CHECK(w.Fixed());
			w.Settle();
			w.at_once = true;
			Time::now += 0.03;
			CHECK(!w.Fixed());
			const auto runs = [&](double sec) { // the clock, and the thread with it
				for (double t = 0; t < sec; t += 0.015) {
					Time::now += 0.015;
					w.Turns(1);
				}
			};
			if (stands) {
				Time::now += 3.1; // (from before the thread's first look)
				w.Turns(1);
				CHECK(w.Get().Failed() == !patient);
				if (patient) runs(2.8);
				CHECK(w.Get().Failed() == !patient);
				if (patient) Time::now += 2.2; // (not a third time)
				w.Turns(1);
			} else {
				runs(2.9);
				CHECK(!w.Get().Failed());
				runs(0.2);
			}
			CHECK(w.Get().Failed() && (w.Get().HowEnded() == Ended::Late) == patient);
			w.Leave();
			w.Turns(5);
			CHECK(w.Settled() && FakeVulkan::Living() == 0 && w.HasLeft() == patient);
			gate.Open();
			Until([&] { return !w.HasLeft(); });
			CHECK(StandInProgram::Ended());
			CheckRules();
		}
	}
}

// The same for the end of a context, when the frames change their size.
PICTURE_TEST(MakoProgramClosesAfterAStandstill) {
	for (const bool patient: {true, false}) {
		Time time;
		StandInProgram::Prepare({.slow_to_close = true});
		MakoWorld w(MakoWorld::OwnProgram {.patient = patient});
		CHECK(!w.Fixed());
		w.Settle();
		w.at_once = true;
		w.size    = {2560, 1440};
		CHECK(!w.Fixed());
		w.Turns(1);
		Time::now += 3.1;
		w.Turns(1);
		CHECK(w.Get().Failed() == !patient);
		Time::now += 3.1;
		w.Turns(1);
		CHECK(w.Get().Failed() && (w.Get().HowEnded() == Ended::Late) == patient);
		w.Drop();
		CHECK(FakeVulkan::Living() == 0 && w.HasLeft() == patient);
		StandInProgram::End();
		Until([&] { return !w.HasLeft(); });
		CheckRules();
	}
}

PICTURE_TEST(MakoAnswerWaits) {
	using Waits = Picture::FrameGen::Mako::AnswerWaits;
	double at   = 100;
	Waits  even;
	for (int i = 0; i < 6000; i++) even.Add(at += 1.0 / 60, 0.012); // each within a refresh, though they come to most of the time
	CHECK(even.Held(at) == 0 && !even.TooMuch(at));
	Waits now_and_then; // one in three seconds is as late as can be: loads, shaders
	for (int i = 0; i < 100; i++) now_and_then.Add(at += 3, 0.1), CHECK(!now_and_then.TooMuch(at));
	Waits burst;
	for (int i = 0; i < 4; i++) burst.Add(at += 0.1, 0.1);
	CHECK(!burst.TooMuch(at) && burst.Held(at) > 0.33);
	CHECK(burst.Held(at + 11) == 0); // forgotten
	burst.Add(at += 0.1, 0.1);
	CHECK(burst.TooMuch(at));
	Waits stood; // the machine did, in most of each
	for (int i = 0; i < 50; i++) stood.Add(at += 0.1, 0.1, false);
	CHECK(stood.Held(at) == 0 && stood.AtMost(1) == 0.1);
	Waits told;
	for (int i = 0; i < 1000; i++) told.Add(at, i < 980 ? 0.0009 : i < 999 ? 0.0041 : 0.25);
	CHECK(told.Describe() == "answers after 1.00 ms (median), 4.25 (99 %), 250.0 at most");
	CHECK(Waits().Describe() == "answers after 0.00 ms (median), 0.00 (99 %), 0.0 at most");
}

// It is given up while its GPU still makes the frame that PRESENT's queue waits for. That frame is the program's to signal: done in its place, the queue
// would read a picture that is half made, and the timeline would be signalled twice with one value. Only of one that ends then, or hangs, no more is hoped.
PICTURE_TEST(MakoProgramGivenUpAtWork) {
	enum class Then { Works, Ends, Hangs };
	const struct {
		bool refuses; // the next one at once; else its answers get slow
		Then then;
	} cases[] = {{false, Then::Works}, {true, Then::Works}, {false, Then::Ends}, {true, Then::Ends}, {true, Then::Hangs}};
	for (const auto& c: cases) {
		StandInProgram::Behaviour how {.slow_at = 2};
		if (c.refuses) how.refuse_at = 3;
		how.before_answer = [](int n, bool) { std::this_thread::sleep_for(std::chrono::milliseconds(n > 2 ? 200 : 0)); };
		StandInProgram::Prepare(std::move(how));
		MakoWorld w(MakoWorld::OwnProgram {});
		CHECK(!w.Fixed() && w.Fixed());
		w.Pause(); // (a history's first input: what is late for it promises no frame that would be waited for between)
		for (int i = 0; i < 3 && !w.Get().Failed(); i++) CHECK(!w.Fixed());
		CHECK(w.Get().Failed() && !FakeVulkan::AllSignalled());
		AtOnce([&] { w.Leave(); });
		w.Turns(700); // (longer than from one look of the watch to the next)
		CHECK(!FakeVulkan::AllSignalled() && !w.Settled() && FakeVulkan::Living("Image") == 3); // the queue has yet to read the frame
		if (c.then == Then::Works) StandInProgram::Work();
		if (c.then == Then::Ends) StandInProgram::End();
		Until([] { return FakeVulkan::AllSignalled(); });
		w.Settle();
		CHECK(FakeVulkan::Living() == 0 && StandInProgram::Ended());
		CheckRules();
	}
}

PICTURE_TEST(MakoProgramOnItsThreads) { // PRESENT, and the stage's thread with the errands. For the thread checker
	StandInProgram::Prepare({});
	MakoWorld w(MakoWorld::OwnProgram {});
	w.at_once = true;
	std::atomic<bool> left {false};
	std::thread       stage([&] {
        while (!left.load() || !w.Settled()) w.Turns(1);
    });
	int made = 0;
	for (int i = 0; i < 400; i++) {
		if (i % 100 == 0) w.size = i % 200 == 0 ? vk::Extent2D {2560, 1440} : vk::Extent2D {3840, 2160};
		made += w.Fixed() ? 1 : 0;
		std::this_thread::sleep_for(std::chrono::microseconds(500));
	}
	w.Leave();
	left = true;
	stage.join();
	CHECK(made > 40 && FakeVulkan::Living() == 0);
	CheckRules();
}

// Whatever Kyty cannot make for it.
PICTURE_TEST(MakoProgramFailedStartLeavesNothing) {
	long calls = 0;
	StandInProgram::Prepare({});
	{
		MakoWorld w(MakoWorld::OwnProgram {});
		CHECK(!w.Fixed() && w.Fixed());
		calls = FakeVulkan::Calls();
	}
	CHECK(calls > 20);
	for (long at = 1; at <= calls; at++) {
		StandInProgram::Prepare({});
		MakoWorld w(MakoWorld::OwnProgram {}, at);
		CHECK(!w.Fixed());
		CheckOff(w);
	}
}
