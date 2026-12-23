// MAKO FG's own program as a generator, against a stand-in for that program (standInProgram.h): in ordinary play, and when the program
// refuses or ends. What Kyty shares with it is three images of the frame's size, 96 MiB at 4K.
#include "generators/makoWorld.h"
#include "generators/standInProgram.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/hostProcess.h"
#include "picture/check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <string>
#include <thread>

#include <sys/resource.h>

using GeneratorTests::MakoWorld;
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
		Picture::MonoSetSource([] { return now; });
	}
	~Time() { Picture::MonoSetSource(nullptr); }
	inline static double now = 0;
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
		MakoWorld w(MakoWorld::OwnProgram {});
		StandInProgram::Prepare({.end_at = at, .then_answer = [&w, at] {
			                         Until([&] { return w.Get().Failed() && (at == 1 || FakeVulkan::TimelineLeft()); });
		                         }});
		for (int i = 1; i <= at; i++) CHECK(w.Fixed() == (i > 1 && i < at));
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
	host.Watch([&] { told = true; });
	CHECK(setrlimit(RLIMIT_NOFILE, &files) == 0);
	auto stopped = std::async(std::launch::async, [&] { host.Stop(); });
	CHECK(stopped.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
	CHECK(StandInProgram::Ended() && !told);
	StandInProgram::Leave();
}

// ---- What takes long is done where the stage's thread does errands: PRESENT makes the generator, gives it frames and leaves it meanwhile.

namespace {
template <class Call>
void AtOnce(Call call) {
	const auto since = std::chrono::steady_clock::now();
	call();
	CHECK(std::chrono::steady_clock::now() - since < std::chrono::milliseconds(200)); // (some checkers make it slow)
}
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
	} cases[] = {{{.in_front = true}, 10}, {{.mute = Mute::Hello}, 120}, {{.mute = Mute::Open}, 120}};
	for (const auto& c: cases) {
		for (const bool leave: {false, true}) {
			Time time;
			StandInProgram::Prepare(c.how);
			MakoWorld w(MakoWorld::OwnProgram {});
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
