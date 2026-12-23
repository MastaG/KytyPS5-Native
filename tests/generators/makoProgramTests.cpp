// MAKO FG's own program as a generator, against a stand-in for that program (standInProgram.h): in ordinary play, and when the program
// refuses or ends. What Kyty shares with it is three images of the frame's size, 96 MiB at 4K.
#include "generators/makoWorld.h"
#include "generators/standInProgram.h"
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

// Failed, and nothing held while the presenter keeps it: it asks a failed generator for no frame and reports no submission any more.
void CheckOff(MakoWorld& w) {
	CHECK(w.Get().Failed());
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

// Without memory for a context the program refuses it, the usual case on a full board. The presenter does not stand still for it, however long
// the program takes to clear up.
PICTURE_TEST(MakoProgramRefusesAContext) {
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
	HostProcess       host;
	std::string       why;
	std::atomic<bool> told {false};
	CHECK(host.Start({.host = "stand-in"}, &why));
	rlimit files {}, none {};
	CHECK(getrlimit(RLIMIT_NOFILE, &files) == 0);
	none.rlim_max = files.rlim_max;
	CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0);
	host.Watch([&] { told = true; });
	CHECK(setrlimit(RLIMIT_NOFILE, &files) == 0);
	auto stopped = std::async(std::launch::async, [&] { host.Stop(); });
	CHECK(stopped.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
	CHECK(StandInProgram::Ended() && !told);
	StandInProgram::Leave();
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
