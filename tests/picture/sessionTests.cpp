#include "graphics/picture/upscale/session.h"
#include "picture/check.h"
#include "picture/fakeSession.h"

#include <atomic>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <utility>

#include <spawn.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace PictureTests;

namespace {
constexpr auto kNothingOwed = [] { return ImageUse::None; };

bool Is(const Session& s, Phase phase, FailedAt failed = FailedAt::None) {
	const Machine m = s.Now();
	return m.phase == phase && m.failed == failed && s.Running() == (phase == Phase::Running);
}
std::string Why() { // of the last line
	const std::string key = "\"why\":\"";
	const size_t      at  = g_last_line.find(key);
	return at == std::string::npos ? "" : g_last_line.substr(at + key.size(), g_last_line.find('"', at + key.size()) - at - key.size());
}
} // namespace

PICTURE_TEST(RunStartsAndStops) {
	FakeSession f;
	CHECK(Is(f.session, Phase::Off) && f.session.Link() == nullptr);
	CHECK(f.Start(FakeServer::Accepts(Wire::kRunsD3d12, "no device")) && f.session.Now().kind == Kind::Fsr3);
	CHECK(Notes::The().Take() == "hlx_connected, hlx_trial" && g_line_of["hlx_connected"].find("\"flags\":\"0x49\",\"runs\":\"d3d12\"") != std::string::npos);
	CHECK(f.session.RunsOn().on == Wire::kRunsD3d12 && f.session.RunsOn().why == "no device" && f.session.Link() != nullptr);
	CHECK(f.session.LastUse() == g_now); // copies into the images may be under way before the first frame

	g_now += 60;
	f.session.StopWhenDrained(kNothingOwed); // nobody has asked
	CHECK(Is(f.session, Phase::Running));
	f.session.NoteUse();
	f.session.AskStop();
	CHECK(Is(f.session, Phase::Draining) && f.session.Link() != nullptr && Notes::The().Take() == "wake");
	g_now += 5;
	f.session.StopWhenDrained([] { return ImageUse::Frames; }); // a frame is owed
	f.session.NoteUse();
	g_now += 0.99;
	f.session.StopWhenDrained(kNothingOwed); // the last use was less than a second ago
	CHECK(Is(f.session, Phase::Draining) && Notes::The().Take().empty());
	g_now += 0.02;
	f.session.StopWhenDrained([&] {
		CHECK(!f.session.Running()); // asked with admission closed
		return ImageUse::None;
	});
	CHECK(Is(f.session, Phase::Off) && f.session.Link() == nullptr);
	CHECK(Notes::The().Take() == "unmap 6, images gone, join, hlx_stopped"); // the server's memory goes last, and is waited for
	char byte;
	CHECK(recv(f.server->own.Get(), &byte, 1, 0) == 0); // it is told by the end of the connection
	CHECK(f.Start()); // and again
}

// What a run took is what its end brings back: of one that has served a frame, and whose server and images go in one.
PICTURE_TEST(RunIsMeasuredAtItsEnd) {
	g_measured      = 0;
	const auto ends = [](bool defer, bool serves, ImageUse use) {
		FakeSession f({}, {}, defer);
		CHECK(f.Start());
		if (serves) f.session.FrameOk();
		if (defer) f.images.Note(ImageWork::Frame, 5);
		f.session.AskStop();
		g_now += 2;
		f.session.StopWhenDrained([use] { return use; });
		CHECK(Is(f.session, Phase::Off));
		return std::exchange(g_measured, 0);
	};
	CHECK(ends(false, true, ImageUse::None) == 1);
	CHECK(ends(false, false, ImageUse::None) == 0 && ends(true, true, ImageUse::None) == 0 && ends(false, true, ImageUse::Unknown) == 0);
	for (const bool late: {false, true}) { // for lack of memory its server goes first: the two parts are counted together, and said to be of such an end
		FakeSession f;
		CHECK(f.Start());
		g_short = 0;
		if (!late) f.session.FrameOk(); // (one that is late has served none in a row)
		CHECK(f.session.GiveWay(f.session.Now().generation));
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(f.session.Now().phase == Phase::Waiting && std::exchange(g_measured, 0) == 1 && g_short == 1);
	}
}

// Where the use of the images is proven a stop does not wait a second for it: only for a frame that is half in. It leaves the images to the GPU's last reader. They
// go as soon as that has passed, not only when the next server needs their memory.
PICTURE_TEST(RunFreesTheImagesLeft) {
	FakeSession f({}, {}, true);
	CHECK(f.Start());
	f.images.Note(ImageWork::Frame, 5);
	f.session.AskStop();
	g_now += 0.2;
	Notes::The().Take();
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Draining));
	g_now += 0.1;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Off) && Notes::The().Take() == "hlx_deferred, images gone, join, hlx_stopped");
	*f.page.Table(Picture::Gpu::SetId::ImagesDone, 5) = 5;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Notes::The().Take() == "unmap 6, hlx_deferred_free");
}

// Pipelining is asked of a helper only, which may know it, and only in a run whose frames may use it; the output image's file is for early release.
PICTURE_TEST(RunAsksForPipelining) {
	constexpr Pipelining kAll {.prerecord = true, .early_start = true, .early_release = true};
	HelperPaths          external;
	external.external_socket = SocketPath();
	{
		FakeSession f(external, kAll);
		CHECK(f.Start() && f.layout.pad == (Wire::kLayoutWantSubmitted | Wire::kLayoutEarlyStart) && f.session.OutputFile() >= 0);
	}
	{
		FakeSession f(external, kAll);
		f.pipelining = false;
		CHECK(f.Start() && f.layout.pad == 0 && f.session.OutputFile() < 0);
	}
	{
		FakeSession f({}, kAll);
		CHECK(f.Start() && f.session.Now().kind == Kind::Fsr3 && f.layout.pad == 0 && f.session.OutputFile() < 0);
	}
}

PICTURE_TEST(RunFailsToStart) {
	FakeSession f;
	auto        refuses = FakeServer::Accepts();
	refuses.status      = 1;
	CHECK(!f.Start(refuses) && Is(f.session, Phase::Failed, FailedAt::Start) && f.session.Link() == nullptr);
	CHECK(Notes::The().Take() == "hlx_start_failed, join" && Why() == "layout_status");
	CHECK(g_last_line == "{\"event\":\"hlx_start_failed\",\"why\":\"layout_status\",\"errno\":0,\"status\":1,\"connect_ms\":0,\"layout_ms\":0,\"limit_ms\":40000}");
	CHECK(!f.session.Now().no_room); // (a refusal alone says nothing of memory)
	CHECK(!f.session.Start(Always(Kind::Fsr3), [] { return true; })); // the same choice is not tried again
	f.session.RefuseForMemory();
	CHECK(f.session.Now().no_room && Is(f.session, Phase::Waiting, FailedAt::Start));
	f.session.NewAttempt();
	CHECK(Is(f.session, Phase::Off) && !f.session.Now().no_room);

	refuses.status = Wire::kStatusNoRoom; // Kyty's own server: it had too little memory
	CHECK(!f.Start(refuses) && Is(f.session, Phase::Waiting, FailedAt::Start) && f.session.Now().no_room && Why() == "layout_status");
	f.session.NewAttempt();

	f.RefusesImages() = true;
	CHECK(!f.Start() && Why() == "import" && !f.session.Now().no_room);
	CHECK(f.session.RunsOn().on == Wire::kRunsVulkan);
	f.session.NewAttempt();
	Notes::The().Take();
	g_kytys_end.Reset(); // no server at all
	CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }) && Soon([&] { return f.session.Now().phase == Phase::Failed; }));
	CHECK(Why() == "fsr3_start" && Notes::The().Take() == "hlx_start_failed, join");
}

// The server builds its network for a trial, before any frame of the game's can wait for it: one that fails there has never run.
PICTURE_TEST(RunTriesFirst) {
	FakeSession f;
	CHECK(f.Start() && f.trial.magic == Wire::kFrameMagic && f.trial.id == 0 && f.trial.reset == 1 && f.trial.rw == 1280 && f.trial.oh == 1440);
	CHECK(f.trial.backend == Wire::kBackendFsr3 && f.server->Nothing());
	CHECK(g_last_line == "{\"event\":\"hlx_trial\",\"backend\":2,\"ms\":0,\"gpu_ms\":2.0,\"render\":[1280,720],\"output\":[2560,1440]}");
	f.session.AskStop();
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);

	for (const int32_t status: {int32_t {Wire::kStatusFailed}, int32_t {Wire::kStatusNoRoom}}) {
		Notes::The().Take();
		f.trial_status = status;
		CHECK(!f.Start() && Is(f.session, status == Wire::kStatusNoRoom ? Phase::Waiting : Phase::Failed, FailedAt::Start) && f.session.Link() == nullptr);
		CHECK(Notes::The().Take() == "hlx_connected, hlx_start_failed, unmap 6, join" && Why() == "trial_status"); // nothing is left of it
		CHECK(f.session.Now().no_room == (status == Wire::kStatusNoRoom));
		f.session.NewAttempt();
	}
}

// The choice has changed while the server came up: it does not build a network for nobody.
PICTURE_TEST(RunTriesNothingForAStop) {
	FakeSession f;
	f.server.emplace();
	g_kytys_end = std::move(f.server->kyty);
	CHECK(f.session.Start(Always(Kind::Fsr3), [&f] {
		return f.session.Connect({.layout = SomeLayout(), .create_flags = [&f] { return f.session.AskStop(), 0u; }, .trial = {}}).has_value();
	}));
	f.server->Reply(FakeServer::Accepts());
	CHECK(Soon([&] { return Is(f.session, Phase::Draining); }));
	(void)f.server->Take<Wire::WireLayout>();
	CHECK(f.server->Nothing());
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Off));
}

// Until its answer is there the session only starts: no frame is let in, and the images are nobody's.
PICTURE_TEST(RunStartsUntilTheTrialIsOver) {
	FakeSession f;
	f.server.emplace();
	g_kytys_end = std::move(f.server->kyty);
	CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }));
	f.server->Reply(FakeServer::Accepts());
	(void)f.server->Take<Wire::WireLayout>(nullptr, 0);
	CHECK(f.server->Take<Wire::WireFrame>(nullptr, 0).id == 0); // (it is under way)
	CHECK(Is(f.session, Phase::Starting) && !f.session.ImagesThere() && f.session.Link() == nullptr && Busy(f.session.Now(), true));
	f.server->Done(0);
	CHECK(Soon([&] { return Is(f.session, Phase::Running); }) && f.session.ImagesThere() && !Busy(f.session.Now(), true));
}

// Two runs have left their images to a GPU that may still get to them. No further start can end well, so none takes anything for it.
PICTURE_TEST(RunGpuStuckTwice) {
	FakeSession f;
	for (uint32_t i = 0; i < Picture::Memory::kMostKept; i++) {
		CHECK(!f.session.GpuStuckTwice() && f.Start());
		f.session.AskStop();
		g_now += 2;
		f.session.StopWhenDrained([] { return ImageUse::Unknown; });
		CHECK(Is(f.session, Phase::Off));
	}
	Notes::The().Take();
	bool worked = false;
	for (const Kind next: {Kind::Hlx, Kind::Fsr3}) { // the restart, and then another choice
		CHECK(!f.session.Start(Always(next), [&] { return worked = true; }) && f.session.GpuStuckTwice());
		CHECK(Is(f.session, Phase::Failed, FailedAt::Start) && Notes::The().Take() == "hlx_start_failed" && Why() == "images_kept" && !worked);
		f.session.NewAttempt();
	}
	CHECK(f.session.Start(Always(Kind::Game), [] { return true; })); // (a diagnostic mode has no such images)
	CHECK(Soon([&] { return Is(f.session, Phase::Running); }));
}

// Where the images prove it themselves, a stop that gave up waiting leaves them to that: two such stops are no reason to start none any more, and when the GPU gets
// through the work after all they go, however late that is and whatever the next upscalers' frames say. The player is told that only a restart helps when it is known
// that the marks of two are lost, and only as long as they are.
PICTURE_TEST(RunLeavesWhatWasGivenUp) {
	for (const bool comes: {true, false}) {
		FakeSession f({}, {}, true);
		const auto  stops = [&f](uint64_t id) {
			f.images.Note(ImageWork::Frame, id);
			f.session.AskStop();
			g_now += 2;
			f.session.StopWhenDrained([] { return ImageUse::Unknown; });
			CHECK(Is(f.session, Phase::Off));
		};
		const auto  passes = [&f](uint64_t id) { // (the GPU writes it)
			const uint64_t at = f.images.DoneAt(ImageWork::Frame, id);
			*reinterpret_cast<volatile uint32_t*>(f.page.Cpu() + (at - f.page.Va())) = static_cast<uint32_t>(id);
			f.session.StopWhenDrained(kNothingOwed); // (the worker's next look)
		};
		CHECK(f.Start());
		stops(5);
		Picture::MonoSetSource([] { return g_now = g_now + 0.25; }); // (a start waits for a while for the memory of the last one)
		CHECK(f.Start());
		stops(5 + Picture::Gpu::kSlots); // (in the same slot: it proves nothing of the first)
		CHECK(Notes::The().Count("hlx_deferred") == 2 && Notes::The().Count("unmap 6") == 0 && !f.session.GpuStuckTwice());
		if (comes) {
			passes(5 + Picture::Gpu::kSlots);
			CHECK(Notes::The().Count("unmap 6") == 1);
			passes(5);
			CHECK(Notes::The().Count("unmap 6") == 2 && Notes::The().Count("memory_kept") == 0 && f.Start());
			continue;
		}
		g_now = g_now + 31;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Notes::The().Count("unmap 6") == 0 && Notes::The().Count("memory_kept") == 2 && f.session.GpuStuckTwice());
		CHECK(!f.session.Start(Always(Kind::Fsr3), [] { return true; }) && Why() == "images_kept" && Is(f.session, Phase::Failed, FailedAt::Start));
		g_now = g_now + 1000;
		passes(5);
		CHECK(Notes::The().Count("unmap 6") == 1 && !f.session.GpuStuckTwice());
		f.session.NewAttempt();
		CHECK(f.Start());
	}
}

// The choice changes while the start is on its way: that is not interrupted, no frame gets in, and what has started is stopped.
PICTURE_TEST(RunStopAskedDuringStart) {
	FakeSession       f;
	std::atomic<bool> go {false};
	const auto        begin = [&](bool ok) {
        go = false;
        CHECK(f.session.Start(Always(Kind::Hlx), [&go, ok] {
            while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return ok;
        }));
        CHECK(Is(f.session, Phase::Starting) && !f.session.Start(Always(Kind::HlxDlss), [] { return true; }) && f.session.Now().kind == Kind::Hlx);
        f.session.AskStop();
        g_now += 10;
        f.session.StopWhenDrained(kNothingOwed);
        CHECK(Is(f.session, Phase::Starting));
        go = true;
        CHECK(Soon([&] { return f.session.Now().phase != Phase::Starting; }));
	};
	begin(true);
	CHECK(Is(f.session, Phase::Draining));
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Off));
	begin(false);
	CHECK(Is(f.session, Phase::Off)); // it was the former choice that failed
}

// The start of the former choice finds too little memory once another one is stored: that is not told of the new one.
PICTURE_TEST(RunFormerStartHasNoRoom) {
	FakeSession       f;
	std::atomic<bool> go {false};
	const auto        begin = [&](bool other_choice) {
		go = false;
		CHECK(f.session.Start(Always(Kind::Hlx), [&] {
			while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			f.session.RefuseForMemory();
			return false;
		}));
		if (other_choice) {
			f.session.AskStop();
			f.session.NewAttempt();
		}
		go = true;
		CHECK(Soon([&] { return f.session.Now().phase != Phase::Starting; }));
	};
	begin(true);
	CHECK(Is(f.session, Phase::Off) && !f.session.Now().no_room);
	begin(false);
	CHECK(Is(f.session, Phase::Waiting, FailedAt::Start) && f.session.Now().no_room);
	f.session.NewAttempt();
	CHECK(!f.session.Now().no_room);
}

// The new choice is stored, and its start is refused before the session is told of the attempt: that word is the new one's, and stays.
PICTURE_TEST(RunNewStartHasNoRoom) {
	FakeSession       f;
	std::atomic<bool> refused {false}, go {false};
	CHECK(f.session.Start(Always(Kind::Hlx), [&] {
		f.session.RefuseForMemory();
		refused = true;
		while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return false;
	}));
	CHECK(Soon([&] { return refused.load(); }));
	f.session.NewAttempt();
	go = true;
	CHECK(Soon([&] { return f.session.Now().phase != Phase::Starting; }));
	CHECK(Is(f.session, Phase::Waiting, FailedAt::Start) && f.session.Now().no_room);
}

// The system has less than the margin left when a frame fails: the run has failed for that, whatever its server says, and its server goes before the images. A
// server that is gone by then has given its memory back, so a look of the last second counts. The next start waits for room.
PICTURE_TEST(RunFailsWhileMemoryIsShort) {
	struct Case {
		double short_for;  // s since the last look that found too little; < 0: none did
		bool   for_memory;
	};
	for (const Case& c: {Case {0, true}, {1.0, true}, {1.1, false}, {-1, false}}) {
		FakeSession f;
		CHECK(f.Start());
		g_measured = g_short = 0;
		f.session.FrameOk();
		if (c.short_for >= 0) FindsMemoryShort(f.session);
		g_now += std::max(0.0, c.short_for);
		f.session.FrameFailed(Refused());
		const uint32_t run = f.session.Now().generation;
		CHECK(Is(f.session, Phase::Draining, FailedAt::Frame) && f.session.Now().no_room == c.for_memory && !f.session.RoomAgain(run));
		Notes::The().Take();
		f.session.StopWhenDrained(kNothingOwed);
		CHECK((Notes::The().Count("hlx_server_gone") == 1) == c.for_memory);
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Is(f.session, c.for_memory ? Phase::Waiting : Phase::Failed, FailedAt::Frame));
		CHECK(g_measured == (c.for_memory ? 1 : 0) && g_short == g_measured); // what it took is known for the next start
		CHECK(!f.session.Start(Always(Kind::Fsr3), [] { return true; }) && !f.session.RoomAgain(run + 1));
		CHECK(f.session.RoomAgain(run) == c.for_memory);
		if (c.for_memory) CHECK(Is(f.session, Phase::Off) && !f.session.Now().no_room && f.Start());
	}
	FakeSession f; // one that had failed before memory ran short: a later frame of it changes nothing of that
	CHECK(f.Start());
	f.session.FrameFailed(Refused());
	FindsMemoryShort(f.session);
	f.session.FrameFailed(Refused());
	CHECK(!f.session.Now().no_room);
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Failed, FailedAt::Frame));
}

// What a wait says of the server that was waited for. With memory above the margin a standstill for it is still one; with none the server lives, and gets a trial.
PICTURE_TEST(RunJudgesALateFrame) {
	struct Case {
		Common::Standstill stood_still;
		bool               for_memory;
	};
	for (const Case& c: {Case {{.full_stall_ms = 300}, true}, {{.full_stall_ms = 300, .late_ms = 400}, true}, {{.full_stall_ms = 250}, false}, {{.late_ms = 400}, false}, {{}, false}}) {
		FakeSession f;
		CHECK(f.Start());
		f.session.FrameOk();
		f.session.NoteMemory({.available = 244, .stalled_ms = 100});
		f.session.FrameFailed(Late(c.stood_still));
		CHECK(f.session.ServedInARow() == 0 && f.session.Now().no_room == c.for_memory);
		if (c.for_memory) {
			CHECK(Is(f.session, Phase::Draining, FailedAt::Frame));
			g_now += 2;
			f.session.StopWhenDrained(kNothingOwed);
			CHECK(Is(f.session, Phase::Waiting, FailedAt::Frame));
			continue;
		}
		CHECK(Is(f.session, Phase::Building) && !f.session.Now().late);
		f.server->Done(0); // (the frame's own answer has come, or not: helperLinkTests.cpp)
		Notes::The().Take();
		f.session.BuildWhenServed(kNothingOwed);
		CHECK(Soon([&] { return Is(f.session, Phase::Running); }));
		CHECK(Notes::The().Take() == "hlx_trial, network new");
		const auto again = f.server->Take<Wire::WireFrame>();
		CHECK(again.id == 0 && again.reset == 1 && again.rw == f.trial.rw && again.oh == f.trial.oh); // the same as at the start
	}
}

// Late again and again while the machine ran: then it is stopped, and comes back by itself later. Not where the machine stood still, nor once in a while, nor for
// what another choice did.
PICTURE_TEST(RunLateTooOften) {
	const auto late = [](FakeSession& f, const Common::Standstill& stood_still = {}) { // and catches up, if it may
		f.session.FrameFailed(Late(stood_still));
		if (!f.session.Builds()) return false;
		f.server->Done(0);
		f.session.BuildWhenServed(kNothingOwed);
		CHECK(Soon([&] { return f.session.Running(); }));
		f.server->TakeAll();
		return true;
	};
	{
		FakeSession f;
		CHECK(f.Start() && late(f));
		g_now += 59;
		CHECK(late(f));
		g_now += 59;
		CHECK(!late(f) && Is(f.session, Phase::Draining, FailedAt::Frame) && f.session.Now().late);
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Is(f.session, Phase::Waiting, FailedAt::Frame) && !f.session.Now().no_room);
		CHECK(f.session.RoomAgain(f.session.Now().generation) && f.Start() && late(f) && late(f) && !late(f)); // it comes back, and has its three again
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		f.session.NewAttempt(); // so has another choice
		CHECK(f.Start() && late(f) && late(f));
	}
	{
		FakeSession f;
		CHECK(f.Start());
		for (int i = 0; i < 20; i++) CHECK(late(f, {.late_ms = 400}));
		for (int i = 0; i < 20; i++, g_now += 61) CHECK(late(f));
		CHECK(late(f) && late(f) && !late(f));
	}
}

// A helper gives its GPU 500 ms as well, says that the frame has failed when they are over, and ends. That is the same lateness: it comes back by itself. One whose
// connection is gone has ended, late or not.
PICTURE_TEST(RunLateServerEndsItself) {
	for (const bool says_so: {true, false}) {
		FakeSession f;
		CHECK(f.Start());
		CHECK(f.session.Link()->Render(7, {}, [](uint64_t) {}).end == FrameEnd::Timeout);
		f.session.FrameFailed(Late());
		if (says_so) f.server->Done(7, Wire::kStatusFailed);
		f.server->TakeAll();
		shutdown(f.server->own.Get(), SHUT_WR);
		f.session.BuildWhenServed(kNothingOwed);
		CHECK(Soon([&] { return Is(f.session, Phase::Draining, FailedAt::Frame); }));
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Is(f.session, says_so ? Phase::Waiting : Phase::Failed, FailedAt::Frame) && !f.session.Now().no_room);
		CHECK(f.session.RoomAgain(f.session.Now().generation) == says_so);
	}
}

// KYTY_HLX_PATIENCE off: a run ends for lack of memory when less than the margin was available, whatever was waited for, and not for what was waited for alone.
PICTURE_TEST(RunWithoutPatienceAsksForTheDipAlone) {
	for (const bool dip: {true, false}) {
		for (const FrameAnswer& answer: {Late(), Late({.full_stall_ms = 400}), Refused()}) {
			FakeSession m({}, {}, false, false);
			CHECK(m.Start());
			m.session.NoteMemory({.available = 500, .stalled_ms = 100});
			m.session.NoteMemory({.available = dip ? 40 : 500, .stalled_ms = 100});
			m.session.FrameFailed(answer);
			CHECK(m.session.Now().no_room == dip);
			g_now += 2;
			m.session.StopWhenDrained(kNothingOwed);
			CHECK(Is(m.session, dip ? Phase::Waiting : Phase::Failed, FailedAt::Frame));
		}
	}
}

PICTURE_TEST(RunWithoutPatience) { // KYTY_HLX_PATIENCE
	FakeSession f({}, {}, false, false);
	f.trial_ms = 50;
	CHECK(f.Start());
	f.session.FrameFailed(Late());
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Failed, FailedAt::Frame) && !f.session.Now().late);
	f.session.NewAttempt();
	f.server.emplace();
	g_kytys_end = std::move(f.server->kyty);
	CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }));
	f.server->Reply(FakeServer::Accepts());
	Notes::The().Take();
	CHECK(Soon([&] { return Is(f.session, Phase::Failed, FailedAt::Start); }) && Notes::The().Count("hlx_late") == 0);
}

// The server lives and does not answer the trial that is to show that it goes on: two seconds, and it is given up. It has not failed for good, and the choice stays.
// During that time the watch cannot take its memory from it; the watch itself needs three seconds to want that (Memory::SecondPressure).
PICTURE_TEST(RunDoesNotCatchUp) {
	for (const bool short_of_memory: {false, true}) {
		FakeSession f;
		CHECK(f.Start());
		f.session.FrameFailed(Late());
		CHECK(Is(f.session, Phase::Building) && !f.session.GiveWay(f.session.Now().generation));
		f.session.BuildWhenServed(kNothingOwed);
		CHECK(f.server->Take<Wire::WireFrame>(nullptr, 0).id == 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(20)); // (it waits)
		if (short_of_memory) FindsMemoryShort(f.session);
		CHECK(Soon([&] { return Is(f.session, Phase::Draining, FailedAt::Frame); }));
		CHECK(g_line_of["hlx_build_failed"].find("\"why\":\"trial_timeout\"") != std::string::npos && g_line_of["hlx_build_failed"].find("\"limit_ms\":2000,") != std::string::npos);
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Is(f.session, Phase::Waiting, FailedAt::Frame) && f.session.Now().no_room == short_of_memory && f.session.Now().late == !short_of_memory);
	}
}

// The trial at the start is late. Where the machine stood still it is waited for once more: it answers, or the machine stands still again. Where the machine ran, that was
// it. The start comes back by itself in either case.
PICTURE_TEST(RunTrialIsLate) {
	enum class Then { Answers, StandsStill, Runs, Stops };
	for (const Then then: {Then::Answers, Then::StandsStill, Then::Runs, Then::Stops}) {
		FakeSession f;
		f.trial_ms = then == Then::Runs ? 50 : HelperLink::kTrialMs;
		f.server.emplace();
		g_kytys_end = std::move(f.server->kyty);
		CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }));
		f.server->Reply(FakeServer::Accepts());
		(void)f.server->Take<Wire::WireLayout>(nullptr, 0);
		CHECK(f.server->Take<Wire::WireFrame>(nullptr, 0).id == 0);
		const double began = g_now;
		if (then == Then::Stops) f.session.AskStop();
		if (then != Then::Runs) {
			std::this_thread::sleep_for(std::chrono::milliseconds(20)); // (it waits)
			g_now = g_now + 25; // in which nobody ran, this thread's waits neither
		}
		if (then == Then::Stops) {
			CHECK(Soon([&] { return Is(f.session, Phase::Off); }));
			continue;
		}
		if (then == Then::Answers || then == Then::StandsStill) {
			std::this_thread::sleep_for(std::chrono::milliseconds(250)); // (it has looked, and waits again)
			CHECK(Is(f.session, Phase::Starting));
		}
		if (then == Then::Answers) {
			f.server->Done(0);
			CHECK(Soon([&] { return f.session.Running(); }));
		} else if (then == Then::StandsStill) {
			g_now = g_now + 25;
			CHECK(Soon([&] { return Is(f.session, Phase::Waiting, FailedAt::Start); }));
			CHECK(f.session.Now().late && !f.session.Now().no_room && Why() == "trial_timeout");
		} else {
			CHECK(Soon([&] { return Is(f.session, Phase::Waiting, FailedAt::Start); }) && f.session.Now().late);
			CHECK(g_line_of["hlx_start_failed"].find("\"limit_ms\":50,") != std::string::npos && g_now == began); // (not once more as long)
		}
		CHECK(Notes::The().Count("hlx_late") == 1 && (then != Then::Answers || f.server->Nothing())); // (no second trial behind the first)
	}
}

// Nor has a server failed that has not laid out in its 40 s.
PICTURE_TEST(RunLayoutIsLate) {
	FakeSession f;
	f.server.emplace();
	g_kytys_end = std::move(f.server->kyty);
	CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }));
	(void)f.server->Take<Wire::WireLayout>(nullptr, 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(20)); // (it waits)
	g_now = g_now + 45;
	CHECK(Soon([&] { return Is(f.session, Phase::Waiting, FailedAt::Start); }) && f.session.Now().late && Why() == "layout_timeout");
}

// The same for a start that a server has begun. What cannot be started at all has nothing to do with memory.
PICTURE_TEST(RunStartFailsWhileMemoryIsShort) {
	FakeSession f;
	f.trial_status = Wire::kStatusFailed;
	FindsMemoryShort(f.session);
	CHECK(!f.Start() && Is(f.session, Phase::Waiting, FailedAt::Start));
	f.session.NewAttempt();
	auto refuses   = FakeServer::Accepts();
	refuses.status = Wire::kStatusFailed;
	CHECK(!f.Start(refuses) && Is(f.session, Phase::Waiting, FailedAt::Start));
	f.session.NewAttempt();
	g_kytys_end.Reset(); // no server at all
	CHECK(f.session.Start(Always(Kind::Fsr3), [&] { return f.Connect(); }) && Soon([&] { return f.session.Now().phase == Phase::Failed; }));
	CHECK(!f.session.Now().no_room);
}

// Another choice is stored just as the start of the former one begins. Whoever stored it saw nothing to stop: Start does.
PICTURE_TEST(RunChoiceChangesAsItStarts) {
	FakeSession f;
	int         asked = 0;
	CHECK(f.session.Start([&asked] { return asked++ == 0 ? Kind::Hlx : Kind::HlxDlss; }, [] { return true; }));
	CHECK(asked == 2 && f.session.Now().kind == Kind::Hlx && Notes::The().Take() == "wake");
	CHECK(Soon([&] { return Is(f.session, Phase::Draining); }));
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(f.session.Start(Always(Kind::HlxDlss), [] { return true; }));
	CHECK(Soon([&] { return Is(f.session, Phase::Running); }));
}

PICTURE_TEST(RunFrameFails) {
	FakeSession f;
	CHECK(f.Start());
	f.session.FrameOk();
	f.session.FrameOk();
	CHECK(f.session.ServedInARow() == 2);
	f.session.FrameFailed(Refused());
	CHECK(f.session.ServedInARow() == 0 && Is(f.session, Phase::Draining, FailedAt::Frame));
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Failed, FailedAt::Frame) && !f.session.Start(Always(Kind::Fsr3), [] { return true; }));
	f.session.NewAttempt();
	CHECK(f.Start() && f.session.ServedInARow() == 0);
	f.session.FrameOk();
	f.session.AskStop();
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(f.session.ServedInARow() == 0); // the next network begins at nothing
	CHECK(f.Start());
	f.session.FrameOk();
	f.session.ForgetServed();
	CHECK(f.session.ServedInARow() == 0);
}

// The player has chosen another upscaler, and a frame of the former one fails after that: the new one starts all the same.
PICTURE_TEST(RunLateFailureOfTheFormerChoice) {
	FakeSession f;
	const auto  stops = [&f] {
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
	};
	CHECK(f.Start());
	f.session.AskStop();
	f.session.NewAttempt();
	f.session.FrameFailed(Refused());
	CHECK(Is(f.session, Phase::Draining));
	stops();
	CHECK(Is(f.session, Phase::Off) && f.Start());

	f.session.FrameFailed(Refused()); // the present one's, before the player chooses another
	f.session.NewAttempt();
	f.session.FrameFailed(Refused()); // and one more of it
	CHECK(Is(f.session, Phase::Draining));
	stops();
	CHECK(Is(f.session, Phase::Off) && f.Start());
}

// ---- With a program behind it: this test itself, in Wine's place ----
namespace {
std::string LastWords(const std::string& socket) { // of the process a helper has left behind
	return socket + ".gone";
}
// Run before main when the test is started as the helper: takes the connection, then does what it was told to.
[[maybe_unused]] const bool g_as_helper = [] {
	const char *what = std::getenv("KYTY_PICTURE_TEST_HELPER"), *socket_path = std::getenv("KYTY_HLX_SOCKET");
	if (what == nullptr || socket_path == nullptr) return false;
	const std::string does(what);
	if (does == "another Kyty's") { // a helper that this test's session has not started, until it is killed
		prctl(PR_SET_NAME, "hlx_server_test");
		std::ofstream(LastWords(socket_path)) << "up";
		pause();
	}
	if (does == "exit") _exit(3);
	if (does == "killed") kill(getpid(), SIGKILL);
	const OwnedFd listens = Listen(socket_path);
	FakeServer    server(OwnedFd(accept(listens.Get(), nullptr, nullptr)));
	unlink(socket_path);
	(void)server.Take<Wire::WireLayout>(nullptr, 0);
	if (does == "killed at the layout") kill(getpid(), SIGKILL);
	if (does == "exits at the layout") { // (its end takes a moment after that of the connection, as Wine's does)
		server.own.Reset();
		usleep(100000);
		_exit(3);
	}
	auto answer   = FakeServer::Accepts();
	answer.status = does == "refuses the layout" ? 1 : 0;
	server.Reply(answer);
	if (answer.status == 0) {
		(void)server.Take<Wire::WireFrame>(nullptr, 0);
		if (does == "killed at the trial") kill(getpid(), SIGKILL);
		if (does == "is late at the trial") {
			usleep(1500000);
			_exit(4);
		}
		server.Done(0);
	}
	char byte;
	(void)recv(server.own.Get(), &byte, 1, 0); // until the game's first frame, or until Kyty closes it
	if (does == "refuses the layout" || does == "does not end") pause(); // (until Kyty ends it)
	if (does == "leaves one behind") prctl(PR_SET_NAME, "hlx_server_test"); // (before the fork: the one left behind has the name from its first moment)
	if (does == "leaves one behind" && fork() == 0) { // what Wine has started ends a little later than Wine
		usleep(200000);
		std::ofstream(LastWords(socket_path)) << "gone";
		_exit(0);
	}
	if (does == "killed at the end" || does == "killed at a frame") kill(getpid(), SIGKILL);
	_exit(does == "exits at a frame" ? 3 : 0);
}();

struct HelperHome {
	HelperHome(): dir(std::filesystem::temp_directory_path() / ("kyty-session-tests-" + std::to_string(getpid()))) {
		namespace fs = std::filesystem;
		fs::create_directories(dir / "bin");
		fs::create_directories(dir / "logs");
		std::ofstream(dir / "bin/wine") << "#!/bin/sh\nexec " << fs::read_symlink("/proc/self/exe").string() << "\n";
		fs::permissions(dir / "bin/wine", fs::perms::owner_all);
		paths.home = paths.proton = paths.runtime_dir = dir.string();
		Common::ChildLauncher::Start(0, nullptr);
	}
	~HelperHome() {
		unsetenv("KYTY_PICTURE_TEST_HELPER");
		std::filesystem::remove_all(dir);
	}
	std::filesystem::path dir;
	HelperPaths           paths;
};
// Starts it. True: it runs then.
bool StartHelperThat(FakeSession& f, const char* does) {
	setenv("KYTY_PICTURE_TEST_HELPER", does, 1);
	Picture::MonoSetSource(nullptr); // (its start takes time)
	Notes::The().Take();
	CHECK(f.session.Start(Always(Kind::Hlx), [&f] { return f.Connect(); }));
	CHECK(Soon([&] { return f.session.Now().phase != Phase::Starting; }));
	return f.session.Running();
}
// The worker's next look, once what is still there may go.
void StopNow(FakeSession& f) {
	g_now = Picture::MonoSec() + 2;
	Picture::MonoSetSource([] { return g_now.load(); });
	f.session.StopWhenDrained(kNothingOwed);
}
} // namespace

PICTURE_TEST(RunHelperServes) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(StartHelperThat(f, "serve") && Notes::The().Take() == "hlx_spawn, hlx_connected, hlx_trial");
	const std::string& line = g_line_of["hlx_connected"];
	CHECK(line.starts_with("{\"event\":\"hlx_connected\",\"process\":\"") && !line.starts_with("{\"event\":\"hlx_connected\",\"process\":\"\""));
	f.session.AskStop();
	StopNow(f);
	CHECK(Is(f.session, Phase::Off) && !f.session.Now().no_room && Notes::The().Take() == "wake, unmap 6, images gone, join, hlx_stopped");
	CHECK(StartHelperThat(f, "killed at the end"));
	f.session.AskStop();
	StopNow(f);
	// The kernel took it for its memory. Nothing of the player's has failed by that: the log has it, he is not told.
	CHECK(Is(f.session, Phase::Off) && !f.session.Now().no_room && Notes::The().Count("hlx_ended") == 1 && Notes::The().Count("hlx_killed") == 1);
}

// The next server never shares the memory with this one: a stop ends when everything the helper has started is gone too.
PICTURE_TEST(RunWaitsForAllOfTheHelper) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(StartHelperThat(f, "leaves one behind"));
	f.session.AskStop();
	StopNow(f);
	CHECK(Is(f.session, Phase::Off) && std::filesystem::exists(LastWords(home.dir.string() + "/kyty-hlx-" + std::to_string(getpid()) + ".sock")));
}

// Another Kyty's helper runs, or one started by hand: a stop does not wait for its end, neither with a helper of its own nor without.
PICTURE_TEST(RunDoesNotWaitForOtherHelpers) {
	const HelperHome  home;
	const std::string other = home.dir.string() + "/other.sock", what = "KYTY_PICTURE_TEST_HELPER=another Kyty's", socket = "KYTY_HLX_SOCKET=" + other;
	const std::string self  = std::filesystem::read_symlink("/proc/self/exe").string();
	char* const       argv[] {const_cast<char*>(self.c_str()), nullptr};
	char* const       envp[] {const_cast<char*>(what.c_str()), const_cast<char*>(socket.c_str()), nullptr};
	pid_t             pid = 0;
	CHECK(posix_spawn(&pid, self.c_str(), nullptr, nullptr, argv, envp) == 0);
	CHECK(Soon([&] { return std::filesystem::exists(LastWords(other)); }));
	const auto stops_at_once = [](FakeSession& f) {
		using Clock             = std::chrono::steady_clock;
		static const auto began = Clock::now();
		static const auto now   = [] { return 1e9 + std::chrono::duration<double>(Clock::now() - began).count(); };
		Picture::MonoSetSource([] { return now(); }); // (long after the last use, and it goes on, so that a wait has its end)
		f.session.AskStop();
		const double before = now();
		f.session.StopWhenDrained(kNothingOwed);
		return Is(f.session, Phase::Off) && now() - before < 2;
	};
	{
		FakeSession f(home.paths);
		CHECK(StartHelperThat(f, "serve") && stops_at_once(f));
	}
	{
		FakeSession f;
		CHECK(f.Start() && stops_at_once(f));
	}
	kill(pid, SIGKILL);
	waitpid(pid, nullptr, 0);
}

// Which shader set FSR 4 took is asked of FSR 4 only, while it runs: the others leave its log alone, which may be of a former start.
PICTURE_TEST(RunNotesTheShaderSet) {
	const HelperHome home;
	std::filesystem::create_directories(home.dir / "dlls/hlx");
	std::ofstream(home.dir / "dlls/hlx/HLX_FSR.log") << "[..] [I] HLX-FSR-4 loaded (build Nov 15 2026 19:28:31)\n"
	                                                    "[..] [I] HLX-FSR-4 own runtime: tier 0 skipped, the game ended while it was being built on this Proton or driver\n"
	                                                    "[..] [I] HLX-FSR-4 own runtime active: pascal-m-std-k03 (tier 1), output 3840x2160\n";
	HelperPaths p     = home.paths;
	p.external_socket = SocketPath();
	FakeSession f(p);
	for (const auto& [kind, note]: {std::pair {Kind::HlxDlss, ""}, std::pair {Kind::HlxFull, ""}, std::pair {Kind::Hlx, "tier 1 (skip list)"}}) {
		CHECK(f.Start(FakeServer::Accepts(), kind) && f.session.Now().kind == kind && f.tier.Note() == note);
		f.session.AskStop();
		g_now += 2;
		f.session.StopWhenDrained(kNothingOwed);
		CHECK(Is(f.session, Phase::Off) && f.tier.Note().empty());
	}
}

// It is gone at a frame: the stop that follows says how it ended, also when the player has already chosen something else.
PICTURE_TEST(RunHelperEndsAtAFrame) {
	const HelperHome home;
	FakeSession      f(home.paths);
	bool             no_room = false;
	const auto       fails   = [&](const char* does, bool other_choice) {
        CHECK(StartHelperThat(f, does));
        Notes::The().Take();
        CHECK(f.session.Link()->Render(1, {}, [](uint64_t) {}).end == FrameEnd::Closed);
        f.session.FrameFailed(Refused());
        if (other_choice) f.session.NewAttempt();
        StopNow(f);
        if (!other_choice) CHECK(f.session.Now().phase == (f.session.Now().no_room ? Phase::Waiting : Phase::Failed));
        const std::string notes = Notes::The().Take();
        no_room                 = f.session.Now().no_room;
        f.session.NewAttempt();
        return notes;
	};
	CHECK(fails("exits at a frame", false) == "unmap 6, images gone, join, hlx_ended, hlx_stopped" && !no_room);
	CHECK(fails("exits at a frame", true) == "unmap 6, images gone, join, hlx_ended, hlx_stopped");
	CHECK(fails("killed at a frame", false) == "unmap 6, images gone, join, hlx_ended, hlx_killed, hlx_stopped" && no_room);
	CHECK(fails("killed at a frame", true) == "unmap 6, images gone, join, hlx_ended, hlx_killed, hlx_stopped" && !no_room); // not the new one's failure
	CHECK(fails("serve", false) == "unmap 6, images gone, join, hlx_ended, hlx_stopped"); // in order (exit code 0), though a frame has failed
}

PICTURE_TEST(RunHelperEndsAtOnce) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(!StartHelperThat(f, "exit") && Is(f.session, Phase::Failed, FailedAt::Start) && Why() == "exited" && !f.session.Now().no_room);
	CHECK(g_last_line.find("\"exited\":1,\"exit_code\":3,\"signal\":0,") != std::string::npos);
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "killed") && f.session.Now().no_room && Notes::The().Take() == "hlx_spawn, hlx_killed, hlx_start_failed");
	CHECK(g_last_line.find("\"exited\":1,\"exit_code\":-1,\"signal\":9,") != std::string::npos);
}

// It took the connection, and is gone before the layout is answered: how it ended is not lost over that.
PICTURE_TEST(RunHelperEndsAtTheLayout) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(!StartHelperThat(f, "killed at the layout") && Is(f.session, Phase::Waiting, FailedAt::Start));
	CHECK(f.session.Now().no_room && Notes::The().Take() == "hlx_spawn, hlx_start_failed, hlx_ended, hlx_killed");
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "exits at the layout") && !f.session.Now().no_room && Notes::The().Take() == "hlx_spawn, hlx_start_failed, hlx_ended");
	CHECK(g_last_line == "{\"event\":\"hlx_ended\",\"exit_code\":3,\"signal\":0}");
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "refuses the layout") && Notes::The().Take() == "hlx_spawn, hlx_start_failed"); // (Kyty ends that one)
}

// The kernel ends it while it builds its network, which is when it takes most of its memory.
PICTURE_TEST(RunHelperEndsAtTheTrial) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(!StartHelperThat(f, "killed at the trial") && Is(f.session, Phase::Waiting, FailedAt::Start) && f.session.Now().no_room);
	CHECK(Notes::The().Take() == "hlx_spawn, hlx_connected, hlx_start_failed, unmap 6, hlx_ended, hlx_killed");
	CHECK(g_line_of["hlx_start_failed"].find("\"why\":\"trial_closed\"") != std::string::npos);
}

// It is late with its network. It is not killed while it may still build that: HLX would leave the shader set out for good.
PICTURE_TEST(RunHelperIsLateAtTheTrial) {
	const HelperHome home;
	FakeSession      f(home.paths);
	f.trial_ms = 100;
	CHECK(!StartHelperThat(f, "is late at the trial") && Is(f.session, Phase::Waiting, FailedAt::Start) && !f.session.Now().no_room);
	CHECK(f.session.Now().late && Notes::The().Count("hlx_late") == 1);
	CHECK(g_line_of["hlx_start_failed"].find("\"why\":\"trial_timeout\"") != std::string::npos);
	CHECK(g_last_line == "{\"event\":\"hlx_ended\",\"exit_code\":4,\"signal\":0}"); // by itself
}

// For lack of memory a helper is ended at once, whatever it is at: one that has to read its own memory back first would take long, and more memory.
PICTURE_TEST(RunHelperGivesWay) {
	const HelperHome home;
	FakeSession      f(home.paths);
	const auto       gives_way = [&](const char* does, bool for_memory) { // seconds until its server has gone; its pictures are still read
		CHECK(StartHelperThat(f, does));
		if (for_memory) {
			CHECK(f.session.GiveWay(f.session.Now().generation));
		} else {
			f.session.AskStop();
		}
		f.session.FrameOk(); // (it is not late)
		usleep(300000); // after the last use
		const double began = Picture::MonoSec();
		f.session.StopWhenDrained([] { return ImageUse::Read; });
		return f.session.Link() == nullptr ? Picture::MonoSec() - began : -1;
	};
	const double took = gives_way("does not end", true);
	CHECK(took >= 0 && took < 1 && Notes::The().Count("hlx_server_gone") == 1 && Notes::The().Count("unmap 6") == 0 && Is(f.session, Phase::Draining, FailedAt::Frame));
	CHECK(Notes::The().Count("hlx_ended") == 0); // (killed by Kyty, not found dead)
	StopNow(f);
	CHECK(Is(f.session, Phase::Waiting, FailedAt::Frame) && f.session.Now().no_room && Notes::The().Count("unmap 6") == 1);
	f.session.NewAttempt();
	CHECK(gives_way("does not end", true) >= 0); // the next one as well
	StopNow(f);
	f.session.NewAttempt();
	CHECK(gives_way("serve", false) == -1); // any other stop waits for the readers first
	StopNow(f);
}

// Somebody else's helper: none is started, none is waited for.
PICTURE_TEST(RunExternalHelper) {
	HelperPaths p;
	p.external_socket = SocketPath();
	FakeSession f(p);
	CHECK(f.Start() && f.session.Now().kind == Kind::Hlx && Notes::The().Take() == "hlx_connected, hlx_trial");
	CHECK(g_line_of["hlx_connected"].starts_with("{\"event\":\"hlx_connected\",\"process\":\"\","));
	f.session.AskStop();
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Off) && Notes::The().Take() == "wake, unmap 6, images gone, join, hlx_stopped");
}

// ---- Another size ----
namespace {
constexpr FrameNumbers At(uint32_t w, uint32_t h) {
	FrameNumbers n;
	n.render = {w, h}, n.output = {2560, 1440}, n.reset = 1;
	return n;
}
struct Dlss { // HLX DLSS, whose network is for one size
	Dlss(): f(Paths()) { CHECK(f.Start(FakeServer::Accepts(), Kind::HlxDlss)), Notes::The().Take(); }
	static HelperPaths Paths() {
		HelperPaths p;
		p.external_socket = SocketPath();
		return p;
	}
	void Turn(ImageUse use = ImageUse::None) {
		f.session.StopWhenDrained([use] { return use; });
		f.session.BuildWhenServed([use] { return use; });
	}
	void Passed(uint64_t id) { *f.page.Table(Picture::Gpu::SetId::ImagesDone, static_cast<uint32_t>(id % Picture::Gpu::kSlots)) = static_cast<uint32_t>(id); } // (the GPU)
	FakeSession f;
};
} // namespace

// A frame comes in another size than the network's. No frame is let in until it has been built for that one: with none of the game's waiting, after those let in
// before were served, and once the GPU has read the last picture, into which the server draws then.
PICTURE_TEST(RunBuildsForAnotherSize) {
	Dlss  d;
	auto& s = d.f.session;
	CHECK(s.BuiltFor() == NetworkSize({1280, 720}, {2560, 1440}) && s.BuildsForSec() == 0);
	d.f.images.Note(ImageWork::Frame, 7);
	s.AskBuild(At(1600, 900));
	CHECK(Is(s, Phase::Building) && s.ImagesThere() && s.Link() != nullptr && Notes::The().Take() == "wake"); // (for the frames that are owed)
	CHECK(!Busy(s.Now(), true) && IsUp(s.Now()) && !StopAhead(s.Now()));                                      // frame generation keeps its memory
	s.AskBuild(At(640, 360)); // one at a time
	d.Turn(ImageUse::Frames);
	d.Turn();
	CHECK(s.Link() != nullptr && d.f.server->Nothing());
	d.Passed(7);
	d.Turn();
	CHECK(s.Link() == nullptr); // the thread that builds has it
	const auto trial = d.f.server->Take<Wire::WireFrame>(nullptr, 0);
	CHECK(trial.id == 0 && trial.rw == 1600 && trial.rh == 900 && trial.reset == 1);
	d.Turn();
	g_now += 3;
	CHECK(Is(s, Phase::Building) && s.BuildsForSec() == 3 && s.Link() == nullptr);
	d.f.server->Done(0);
	CHECK(Soon([&] { return Is(s, Phase::Running); }) && s.Link() != nullptr && s.BuiltFor() == NetworkSize({1600, 900}, {2560, 1440}));
	CHECK(Notes::The().Take() == "hlx_trial, network new" && s.BuildsForSec() == 0);
	s.AskBuild(At(1280, 720)); // and again
	d.Turn();
	CHECK(d.f.server->Take<Wire::WireFrame>(nullptr, 0).rw == 1280);
	d.f.server->Done(0);
	CHECK(Soon([&] { return Is(s, Phase::Running); }));
	s.AskStop();
	g_now += 2;
	d.Turn();
	CHECK(Is(s, Phase::Off) && !s.BuiltFor());

	FakeSession other; // (Kyty's own FSR 3.1 takes every size)
	CHECK(other.Start() && !other.session.BuiltFor());
}

// What can come between: a stop before it begins and while it builds, a frame that fails before it, one that cannot be built, an end mark that never comes.
PICTURE_TEST(RunBuildEndsOtherwise) {
	const auto ends = [](Dlss& d) { // the stop that follows
		g_now += 2;
		d.Turn();
		CHECK(!d.f.session.BuiltFor());
		return d.f.session.Now();
	};
	{
		Dlss d;
		d.f.session.AskBuild(At(1600, 900));
		d.f.session.AskStop();
		d.Turn(ImageUse::Frames);
		CHECK(Is(d.f.session, Phase::Draining) && d.f.session.Link() != nullptr && d.f.server->Nothing()); // (they are served still)
		CHECK(ends(d).phase == Phase::Off);
	}
	{
		Dlss d;
		d.f.session.AskBuild(At(1600, 900));
		d.Turn();
		(void)d.f.server->Take<Wire::WireFrame>(nullptr, 0);
		d.f.session.AskStop();
		CHECK(!d.f.session.GiveWay(d.f.session.Now().generation) && Is(d.f.session, Phase::Building)); // (asked again when it has been built)
		d.f.server->Done(0);
		CHECK(Soon([&] { return Is(d.f.session, Phase::Draining); }) && ends(d).phase == Phase::Off);
	}
	{
		Dlss d;
		d.f.session.AskBuild(At(1600, 900));
		d.f.session.FrameFailed(Refused());
		CHECK(Is(d.f.session, Phase::Draining, FailedAt::Frame) && d.f.server->Nothing());
		const auto m = ends(d);
		CHECK(m.phase == Phase::Failed && m.failed == FailedAt::Frame && !m.no_room);
	}
	{
		Dlss d;
		d.f.session.AskBuild(At(1600, 900));
		d.Turn();
		(void)d.f.server->Take<Wire::WireFrame>(nullptr, 0);
		d.f.server->Done(0, Wire::kStatusNoRoom);
		CHECK(Soon([&] { return Is(d.f.session, Phase::Draining, FailedAt::Frame); }) && Notes::The().Count("hlx_build_failed") == 1);
		const auto m = ends(d);
		CHECK(m.phase == Phase::Waiting && m.no_room);
	}
	{
		Dlss d; // (another reason, or none, while memory is short)
		d.f.session.AskBuild(At(1600, 900));
		d.Turn();
		(void)d.f.server->Take<Wire::WireFrame>(nullptr, 0);
		FindsMemoryShort(d.f.session);
		d.f.server->Done(0, Wire::kStatusFailed);
		CHECK(Soon([&] { return Is(d.f.session, Phase::Draining, FailedAt::Frame); }) && ends(d).phase == Phase::Waiting);
	}
	{
		Dlss d;
		d.f.images.Note(ImageWork::Frame, 7);
		d.f.session.AskBuild(At(1600, 900));
		g_now += 30;
		d.Turn();
		CHECK(Is(d.f.session, Phase::Building));
		g_now += 1;
		d.Turn();
		CHECK(Is(d.f.session, Phase::Draining, FailedAt::Frame) && d.f.server->Nothing());
		CHECK(g_line_of["hlx_build_failed"] == "{\"event\":\"hlx_build_failed\",\"why\":\"a lost end mark\"}");
	}
}

PICTURE_TEST(NetworkSizeRule) {
	constexpr NetworkSize kA {{1920, 1080}, {3840, 2160}}, kB {{1600, 900}, {3840, 2160}};
	CHECK(NetworkSize::Of(kA.Packed()) == kA && NetworkSize::Of(kB.Packed()) == kB && NetworkSize {}.Packed() == 0);
	SizeChanges c;
	const auto  serves = [&c](int frames) {
        for (int i = 0; i < frames; i++) c.Taken();
	};
	double now = 100;
	for (int i = 0; i < 20; i++) { // a size that lasts for a second and more is built for at once
		CHECK(c.Due(i % 2 == 0 ? kA : kB, now++) && !c.InVain());
		serves(SizeChanges::kWorthIt);
	}
	CHECK(c.Due(kA, now)); // one that does not: once more at once, then only after it has lasted, longer each time
	serves(SizeChanges::kWorthIt - 1);
	CHECK(c.Due(kB, now) && !c.InVain());
	for (const double wait: {0.5, 1.0, 2.0, 4.0, 8.0, 8.0, 8.0}) {
		CHECK(!c.Due(kA, now) && c.InVain());
		now += wait / 2;
		CHECK(!c.Due(kB, now)); // (another one again: from the start)
		now += wait - 0.01;
		CHECK(!c.Due(kB, now));
		now += 0.02;
		CHECK(c.Due(kB, now));
		serves(5);
	}
	int builds = 0;
	for (int i = 0; i < 6000; i++) builds += c.Due({{1000u + static_cast<uint32_t>(i % 7), 900}, {3840, 2160}}, now += 0.016) ? 1 : 0; // never the same twice
	CHECK(builds == 0 && c.InVain());
	serves(SizeChanges::kWorthIt);
	CHECK(!c.InVain() && c.Due(kA, now) && !c.InVain());
}
