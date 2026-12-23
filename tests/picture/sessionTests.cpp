#include "graphics/picture/upscale/session.h"
#include "picture/check.h"
#include "picture/fakeSession.h"

#include <atomic>
#include <csignal>
#include <filesystem>
#include <fstream>

#include <unistd.h>

using namespace PictureTests;

namespace {
constexpr auto kNothingOwed = [] { return true; };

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
	CHECK(f.Start(FakeServer::Accepts(Wire::kRunsD3d12, "no device")) && f.session.Now().network == Network::Fsr31);
	CHECK(Notes::The().Take() == "hlx_connected" && g_last_line.find("\"flags\":\"0x49\",\"runs\":\"d3d12\"") != std::string::npos);
	CHECK(f.session.RunsOn().on == Wire::kRunsD3d12 && f.session.RunsOn().why == "no device" && f.session.Link() != nullptr);
	CHECK(f.session.LastUse() == g_now); // copies into the images may be under way before the first frame

	g_now += 60;
	f.session.StopWhenDrained(kNothingOwed); // nobody has asked
	CHECK(Is(f.session, Phase::Running));
	f.session.NoteUse();
	f.session.AskStop();
	CHECK(Is(f.session, Phase::Draining) && f.session.Link() != nullptr && Notes::The().Take() == "wake");
	g_now += 5;
	f.session.StopWhenDrained([] { return false; }); // a frame is owed
	f.session.NoteUse();
	g_now += 0.99;
	f.session.StopWhenDrained(kNothingOwed); // the last use was less than a second ago
	CHECK(Is(f.session, Phase::Draining) && Notes::The().Take().empty());
	g_now += 0.02;
	f.session.StopWhenDrained([&] {
		CHECK(!f.session.Running()); // asked with admission closed
		return true;
	});
	CHECK(Is(f.session, Phase::Off) && f.session.Link() == nullptr);
	CHECK(Notes::The().Take() == "unmap 6, images gone, join, hlx_stopped"); // the server's memory goes last, and is waited for
	char byte;
	CHECK(recv(f.server->own.Get(), &byte, 1, 0) == 0); // it is told by the end of the connection
	CHECK(f.Start()); // and again
}

PICTURE_TEST(RunFailsToStart) {
	FakeSession f;
	auto        refuses = FakeServer::Accepts();
	refuses.status      = 1;
	CHECK(!f.Start(refuses) && Is(f.session, Phase::Failed, FailedAt::Start) && f.session.Link() == nullptr);
	CHECK(Notes::The().Take() == "hlx_start_failed, join" && Why() == "layout_status");
	CHECK(g_last_line == "{\"event\":\"hlx_start_failed\",\"why\":\"layout_status\",\"errno\":0,\"status\":1,\"connect_ms\":0,\"layout_ms\":0,\"limit_ms\":40000}");
	CHECK(!f.session.Start(Always(Network::Fsr31), [] { return true; })); // the same choice is not tried again
	f.session.RefuseForMemory();
	CHECK(f.session.NoRoom());
	f.session.NewAttempt();
	CHECK(Is(f.session, Phase::Off) && !f.session.NoRoom());

	f.RefusesImages() = true;
	CHECK(!f.Start() && Why() == "import");
	CHECK(f.session.RunsOn().on == Wire::kRunsVulkan);
	f.session.NewAttempt();
	Notes::The().Take();
	g_kytys_end.Reset(); // no server at all
	CHECK(f.session.Start(Always(Network::Fsr31), [&] { return f.Connect(); }) && Soon([&] { return f.session.Now().phase == Phase::Failed; }));
	CHECK(Why() == "fsr3_start" && Notes::The().Take() == "hlx_start_failed, join");
}

// The choice changes while the start is on its way: that is not interrupted, no frame gets in, and what has started is stopped.
PICTURE_TEST(RunStopAskedDuringStart) {
	FakeSession       f;
	std::atomic<bool> go {false};
	const auto        begin = [&](bool ok) {
        go = false;
        CHECK(f.session.Start(Always(Network::Fsr4), [&go, ok] {
            while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return ok;
        }));
        CHECK(Is(f.session, Phase::Starting) && !f.session.Start(Always(Network::Dlss), [] { return true; }) && f.session.Now().network == Network::Fsr4);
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

// Another choice is stored just as the start of the former one begins. Whoever stored it saw nothing to stop: Start does.
PICTURE_TEST(RunChoiceChangesAsItStarts) {
	FakeSession f;
	int         asked = 0;
	CHECK(f.session.Start([&asked] { return asked++ == 0 ? Network::Fsr4 : Network::Dlss; }, [] { return true; }));
	CHECK(asked == 2 && f.session.Now().network == Network::Fsr4 && Notes::The().Take() == "wake");
	CHECK(Soon([&] { return Is(f.session, Phase::Draining); }));
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(f.session.Start(Always(Network::Dlss), [] { return true; }));
	CHECK(Soon([&] { return Is(f.session, Phase::Running); }));
}

PICTURE_TEST(RunFrameFails) {
	FakeSession f;
	CHECK(f.Start());
	f.session.FrameOk();
	f.session.FrameOk();
	CHECK(f.session.ServedInARow() == 2 && f.session.Now().proven);
	f.session.FrameFailed();
	CHECK(f.session.ServedInARow() == 0 && Is(f.session, Phase::Draining, FailedAt::Frame));
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Failed, FailedAt::Frame) && !f.session.Start(Always(Network::Fsr31), [] { return true; }));
	f.session.NewAttempt();
	CHECK(f.Start() && f.session.ServedInARow() == 0);
	f.session.FrameOk();
	f.session.AskStop();
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(f.session.ServedInARow() == 1); // a stop is no failure
	f.session.ForgetServed();
	CHECK(f.session.ServedInARow() == 0);
}

// ---- With a program behind it: this test itself, in Wine's place ----
namespace {
// Run before main when the test is started as the helper: takes the connection, then does what it was told to.
[[maybe_unused]] const bool g_as_helper = [] {
	const char *what = std::getenv("KYTY_PICTURE_TEST_HELPER"), *socket_path = std::getenv("KYTY_HLX_SOCKET");
	if (what == nullptr || socket_path == nullptr) return false;
	const std::string does(what);
	if (does == "exit") _exit(3);
	if (does == "killed") kill(getpid(), SIGKILL);
	const OwnedFd listens = Listen(socket_path);
	FakeServer    server(OwnedFd(accept(listens.Get(), nullptr, nullptr)));
	unlink(socket_path);
	(void)server.Take<Wire::WireLayout>(nullptr, 0);
	if (does == "killed at the layout") kill(getpid(), SIGKILL);
	if (does == "exits at the layout") _exit(3);
	auto answer   = FakeServer::Accepts();
	answer.status = does == "refuses the layout" ? 1 : 0;
	server.Reply(answer);
	char byte;
	(void)recv(server.own.Get(), &byte, 1, 0); // until the first frame, or until Kyty closes it
	if (does == "refuses the layout") pause(); // (until Kyty ends it)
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
	CHECK(f.session.Start(Always(Network::Fsr4), [&f] { return f.Connect(); }));
	CHECK(Soon([&] { return f.session.Now().phase != Phase::Starting; }));
	return f.session.Running();
}
// The worker's next look, once what is still there may go.
void StopNow(FakeSession& f) {
	g_now = Picture::MonoSec() + 2;
	Picture::MonoSetSource([] { return g_now; });
	f.session.StopWhenDrained(kNothingOwed);
}
} // namespace

PICTURE_TEST(RunHelperServes) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(StartHelperThat(f, "serve") && Notes::The().Take() == "hlx_spawn, hlx_connected");
	CHECK(g_last_line.starts_with("{\"event\":\"hlx_connected\",\"process\":\"") && !g_last_line.starts_with("{\"event\":\"hlx_connected\",\"process\":\"\""));
	f.session.AskStop();
	StopNow(f);
	CHECK(Is(f.session, Phase::Off) && !f.session.NoRoom() && Notes::The().Take() == "wake, unmap 6, images gone, join, hlx_stopped");
	CHECK(StartHelperThat(f, "killed at the end"));
	f.session.AskStop();
	StopNow(f);
	CHECK(f.session.NoRoom() && Notes::The().Count("hlx_ended") == 1 && Notes::The().Count("hlx_killed") == 1); // the kernel took it for its memory
}

// It is gone at a frame: the stop that follows says how it ended, also when the player has already chosen something else.
PICTURE_TEST(RunHelperEndsAtAFrame) {
	const HelperHome home;
	FakeSession      f(home.paths);
	const auto       fails = [&](const char* does, bool other_choice) {
        CHECK(StartHelperThat(f, does));
        Notes::The().Take();
        CHECK(f.session.Link()->Render(1, {}, [](uint64_t) {}).end == FrameEnd::Closed);
        f.session.FrameFailed();
        if (other_choice) f.session.NewAttempt();
        StopNow(f);
        const std::string notes = Notes::The().Take();
        f.session.NewAttempt();
        return notes;
	};
	CHECK(fails("exits at a frame", false) == "unmap 6, images gone, join, hlx_ended, hlx_stopped" && !f.session.NoRoom());
	CHECK(fails("exits at a frame", true) == "unmap 6, images gone, join, hlx_ended, hlx_stopped");
	CHECK(fails("killed at a frame", false) == "unmap 6, images gone, join, hlx_ended, hlx_killed, hlx_stopped");
	CHECK(fails("serve", false) == "unmap 6, images gone, join, hlx_ended, hlx_stopped"); // in order (exit code 0), though a frame has failed
}

PICTURE_TEST(RunHelperEndsAtOnce) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(!StartHelperThat(f, "exit") && Is(f.session, Phase::Failed, FailedAt::Start) && Why() == "exited" && !f.session.NoRoom());
	CHECK(g_last_line.find("\"exited\":1,\"exit_code\":3,\"signal\":0,") != std::string::npos);
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "killed") && f.session.NoRoom() && Notes::The().Take() == "hlx_spawn, hlx_killed, hlx_start_failed");
	CHECK(g_last_line.find("\"exited\":1,\"exit_code\":-1,\"signal\":9,") != std::string::npos);
}

// It took the connection, and is gone before the layout is answered: how it ended is not lost over that.
PICTURE_TEST(RunHelperEndsAtTheLayout) {
	const HelperHome home;
	FakeSession      f(home.paths);
	CHECK(!StartHelperThat(f, "killed at the layout") && Is(f.session, Phase::Failed, FailedAt::Start));
	CHECK(f.session.NoRoom() && Notes::The().Take() == "hlx_spawn, hlx_start_failed, hlx_ended, hlx_killed");
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "exits at the layout") && !f.session.NoRoom() && Notes::The().Take() == "hlx_spawn, hlx_start_failed, hlx_ended");
	CHECK(g_last_line == "{\"event\":\"hlx_ended\",\"exit_code\":3,\"signal\":0}");
	f.session.NewAttempt();
	CHECK(!StartHelperThat(f, "refuses the layout") && Notes::The().Take() == "hlx_spawn, hlx_start_failed"); // (Kyty ends that one)
}

// Somebody else's helper: none is started, none is waited for.
PICTURE_TEST(RunExternalHelper) {
	HelperPaths p;
	p.external_socket = SocketPath();
	FakeSession f(p);
	CHECK(f.Start() && f.session.Now().network == Network::Fsr4 && Notes::The().Take() == "hlx_connected");
	CHECK(g_last_line.starts_with("{\"event\":\"hlx_connected\",\"process\":\"\","));
	f.session.AskStop();
	g_now += 2;
	f.session.StopWhenDrained(kNothingOwed);
	CHECK(Is(f.session, Phase::Off) && Notes::The().Take() == "wake, unmap 6, images gone, join, hlx_stopped");
}
