// gamescope's picture for KytyLink's entry "Steam" (src/link_steam), without gamescope and without a graphics card: a made-up one, a process of its own (`link_steam_tests gamescope ...`), offers what gamescope
// offers and says of each consumer that goes whether it went in the order that gamescope survives. PipeWire is one of our own, in a folder of its own. Without PipeWire's programs there is nothing to test (134).
#include "LinkSteamWorld.h"
#include "link_steam/busySign.h"
#include "link_steam/capture.h"
#include "link_steam/stillScreen.h"

#include <sys/socket.h>

using namespace Libs::LinkSteam;

namespace {

uint32_t NumberIn(const Capture::Picture& p) {
	uint32_t number = 0;
	CHECK(pread(p.fd, &number, sizeof(number), p.offset) == sizeof(number));
	return number;
}

// ---- The tests

// Pictures come in order, the newest counts, and at rest none comes; it goes in the right order while pictures flow, by itself.
void PicturesAndTheEnd(World& world) {
	const auto  log       = world.folder / "one";
	const pid_t gamescope = world.Gamescope("one");
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why) && capture.Now() == Capture::State::There && !capture.IsHdr());
	CHECK(capture.Width() == 640 && capture.Height() == 360);
	Capture::Picture p;
	CHECK(!capture.Take(p, 100)); // nothing before it is wanted
	capture.Want(true);
	world.Join();
	CHECK(capture.Take(p, 3000));
	CHECK(p.width == 640 && p.height == 360 && p.stride == 2560 && p.bytes == 640 * 360 * 4 && !p.hdr && p.fd >= 0 && p.at_us <= NowUs() && NowUs() - p.at_us < 1000000);
	uint32_t last = NumberIn(p);
	for (int i = 0; i < 30; i++) {
		Capture::Picture next;
		CHECK(capture.Take(next, 1000) && next.buffer != p.buffer);
		CHECK(NumberIn(next) > last);
		last = NumberIn(next);
		capture.GiveBack(p.buffer);
		p = next;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(200)); // some twenty pictures that nobody takes: the newest is kept, and nothing jams
	Capture::Picture late;
	CHECK(capture.Take(late, 1000) && NumberIn(late) > last + 10);
	capture.GiveBack(p.buffer);
	capture.GiveBack(late.buffer);
	capture.GiveBack(late.buffer); // twice does no harm

	capture.Want(false);
	CHECK(Within(2000, [&] { return Read(log).ends_with("rests\n"); }));
	CHECK(!capture.Take(p, 200));
	capture.Want(true);
	CHECK(capture.Take(p, 3000));

	const auto began = NowUs(); // with one still out, and pictures flowing
	capture.End();
	CHECK(NowUs() - began >= Capture::RESTS_US && NowUs() - began < Capture::CLOSES_US + 2000000 && capture.Now() == Capture::State::Off);
	CHECK(Within(2000, [&] { return Count(Read(log), "taken-at-rest") >= 3; }));
	CHECK(Count(Read(log), "taken-while-it-flows") == 0);
	CHECK(Count(Read(log), "agreed sdr card") >= 1 && Count(Read(log), "shared") == 0);

	CHECK(capture.Begin(why)); // and once more, never wanted: nothing to wait for
	const auto again = NowUs();
	capture.End();
	CHECK(NowUs() - again < 1000000);
	End(gamescope);
}

// gamescope hangs while pictures flow: the capture is kept as long as that lasts, and goes at once when gamescope has gone, or PipeWire.
void Hangs(World& world, bool server) {
	const pid_t gamescope = world.Gamescope(server ? "hangs too" : "hangs");
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join();
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	capture.GiveBack(p.buffer);
	kill(gamescope, SIGSTOP);
	const auto began = NowUs();
	CHECK(!capture.Rest(500000) && NowUs() - began < 1000000); // whoever cannot wait is told
	std::atomic_bool over {false};
	std::thread      ends([&] {
		capture.End();
		over = true;
	});
	CHECK(!Within(static_cast<int>(Capture::CLOSES_US / 1000) + 1500, [&] { return over.load(); }) && world.IsTaken());
	if (server) {
		world.ServerEnds();
	} else {
		End(gamescope);
	}
	CHECK(Within(2000, [&] { return over.load(); }));
	ends.join();
	if (server) {
		End(gamescope);
	}
}

// Somebody else looks at the screen as well, and stays (a recording): this one comes and goes, again and again, and nothing of it is felt by gamescope or by him.
void BesideAnother(World& world) {
	const auto  log       = world.folder / "beside";
	const pid_t gamescope = world.Gamescope("beside");
	const pid_t other     = Start({world.self, "consumer"});
	world.Join();
	CHECK(Within(3000, [&] { return Read(log).find("flows") != std::string::npos; }));
	for (int i = 0; i < 3; i++) {
		Capture     capture;
		std::string why;
		CHECK(capture.Begin(why));
		capture.Want(true);
		world.Join(1, 2);
		Capture::Picture p;
		CHECK(capture.Take(p, 3000));
		capture.GiveBack(p.buffer);
		const auto began = NowUs();
		CHECK(capture.Rest(2000000) && NowUs() - began >= Capture::RESTS_US);
		capture.End();
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		CHECK(Count(Read(log), "taken") == 0 && Count(Read(log), "rests") == 0 && Count(Read(log), "flows") == 1);
	}
	End(other);
	CHECK(Within(3000, [&] { return Count(Read(log), "taken-while-it-flows") > 0; })); // he is killed, and was the last one: so his going is seen
	End(gamescope);
}

// The control for the test above: one that is killed while pictures flow does what gamescope can crash by, and the made-up one sees it.
void Killed(World& world) {
	const auto  log       = world.folder / "killed";
	const pid_t gamescope = world.Gamescope("killed");
	const pid_t consumer  = Start({world.self, "consumer"});
	world.Join();
	CHECK(Within(3000, [&] { return Read(log).find("flows") != std::string::npos; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	End(consumer);
	CHECK(Within(3000, [&] { return Count(Read(log), "taken-while-it-flows") > 0; }));
	End(gamescope);
}

// HDR as soon as it is offered, and then nothing else; when it is switched off, the consumer hears of it and begins anew.
void Hdr(World& world) {
	const auto  log       = world.folder / "hdr";
	const pid_t gamescope = world.Gamescope("hdr", {"hdr"});
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why) && capture.IsHdr());
	capture.Want(true);
	world.Join();
	Capture::Picture p;
	CHECK(capture.Take(p, 3000) && p.hdr);
	capture.GiveBack(p.buffer);
	kill(gamescope, SIGUSR1);
	CHECK(Within(3000, [&] { return capture.Now() == Capture::State::Changed; }));
	CHECK(Count(Read(log), "agreed sdr") == 0);
	capture.End();
	CHECK(capture.Begin(why) && !capture.IsHdr());
	capture.Want(true);
	world.Join();
	CHECK(capture.Take(p, 3000) && !p.hdr);
	capture.End();
	End(gamescope);
}

// Two of them: the session's own was there first. When it goes, that is said at once, and nothing waits.
void OldestAndLost(World& world) {
	Capture     capture;
	std::string why;
	CHECK(!capture.Begin(why) && why == "No screen");
	const pid_t session = world.Gamescope("session"), nested = world.Gamescope("nested");
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join(1);
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	End(nested);
	CHECK(capture.Now() == Capture::State::There);
	End(session);
	CHECK(Within(3000, [&] { return capture.Now() == Capture::State::Lost; }));
	const auto began = NowUs();
	capture.End();
	CHECK(NowUs() - began < 1000000);
}

void Busy(const World& world) {
	const auto file = BusyFile(world.folder);
	CHECK(!IsBusy(file)); // none
	std::ofstream(file) << "";
	CHECK(!IsBusy(file)); // nobody holds it
	const pid_t holder = Start({world.self, "holder", file.string()});
	CHECK(Within(3000, [&] { return IsBusy(file); }));
	End(holder);
	CHECK(Within(3000, [&] { return !IsBusy(file); })); // no sign is left behind
	chmod(file.c_str(), 0);
	CHECK(geteuid() == 0 || IsBusy(file)); // it cannot be looked at
	fs::remove(file);
}

// By what gamescope says of itself. (That it helps is to be seen with a real one only.)
void TheStopgap() {
	const auto is = [](const char* version) { return StillScreen::NeedsMenu(version); };
	CHECK(is("[gamescope] [\x1b[0;34mInfo\x1b[0m]  \x1b[0;37mconsole:\x1b[0m gamescope version 3.17.1 (gcc 16.2.1)\n"));
	CHECK(is("gamescope version 3.16.14-2-gabcdef0 (gcc 15.1.1)") && is("gamescope version 3.9.0"));
	CHECK(!is("gamescope version 3.17.2 (gcc 16.2.1)") && !is("gamescope version 3.17.10") && !is("gamescope version 4.0.0"));
	CHECK(!is("") && !is("sh: line 1: exec: gamescope: not found") && !is("gamescope version ") && !is("gamescope version 3.17") && !is("gamescope version of today"));
	StillScreen still;
	still.Begin("gamescope version 3.17.2");
	CHECK(!still.IsThere());
	still.End();
	still.End();
}

} // namespace

// Wanted and not any more, before PipeWire has heard of either: that nothing is said to run counts for nothing then.
void Unheard(World& world) {
	const pid_t gamescope = world.Gamescope("unheard");
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	world.ServerHangs(true);
	capture.Want(true);
	const bool rests = capture.Rest(4 * Capture::RESTS_US);
	world.ServerHangs(false);
	CHECK(!rests && capture.Rest(2000000));
	capture.End();
	End(gamescope);
}

// Wanted and not any more in one moment, and gamescope takes its time to answer: its rest begins with that answer, and not with the pause.
// Not in time: it takes longer than it is waited for, and loses its buffers. It has not been told to draw by then, and never is.
void AnswersLate(World& world, bool in_time) {
	const auto  log       = world.folder / (in_time ? "late" : "later");
	const pid_t gamescope = world.Gamescope(log.filename().c_str());
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join();
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	capture.GiveBack(p.buffer);
	CHECK(capture.Rest(2 * Capture::CLOSES_US));
	CHECK(Hold(getpid(), "KytyLinkSteam", 500) == 1); // so that both go out together
	capture.Want(true);
	kill(gamescope, SIGSTOP);
	capture.Want(false);
	if (!in_time) {
		const auto from = NowUs();
		CHECK(capture.Rest(2 * Capture::CLOSES_US));
		capture.End();
		CHECK(NowUs() - from < 8000000);
		std::this_thread::sleep_for(std::chrono::microseconds(from + 8000000 - NowUs()));
		CHECK(Count(Read(log), "taken") == 0); // it has heard of nothing
		kill(gamescope, SIGCONT);
		CHECK(Within(3000, [&] { return Count(Read(log), "taken-at-rest") > 0; }));
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		CHECK(Count(Read(log), "flows\n") == 1 && Count(Read(log), "taken-while-it-flows") == 0); // (the one time is that before)
		End(gamescope);
		return;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(3000));
	const auto answers_at = NowUs();
	kill(gamescope, SIGCONT);
	CHECK(capture.Rest(2 * Capture::CLOSES_US));
	std::printf("  at rest %.2f s after the answer\n", static_cast<double>(NowUs() - answers_at) / 1e6);
	CHECK(NowUs() - answers_at >= Capture::CLOSES_US);
	capture.End();
	End(gamescope);
}

// The connection to PipeWire breaks, by another error than when PipeWire goes: PipeWire lives, and has put this away. Nobody answers any more, and nobody is waited for.
std::atomic_bool g_breaks {false};

void Breaks(World& world) {
	const pid_t gamescope = world.Gamescope("breaks");
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join();
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	capture.GiveBack(p.buffer);
	g_breaks = true;
	capture.Want(false); // (what PipeWire says to that is what cannot be read)
	const bool rests = capture.Rest(3000000);
	g_breaks         = false;
	CHECK(rests && capture.Now() == Capture::State::Lost);
	capture.End();
	End(gamescope);
}

// The other one goes, and this does not hear of it before it goes as well: then it is the last one, and has to wait for gamescope.
void TheOtherGoes(World& world) {
	const auto            log       = world.folder / "goes";
	const pid_t           gamescope = world.Gamescope("goes", {"slow"}); // (so that it does not matter how long this machine takes for what comes)
	const pid_t           other     = Start({world.self, "consumer"});
	world.Join();
	CHECK(Within(3000, [&] { return Read(log).find("flows") != std::string::npos; }));
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join(1, 2);
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	capture.GiveBack(p.buffer);
	CHECK(capture.Rest(2000000));
	CHECK(Hold(getpid(), "KytyLinkSteam") == 1); // PipeWire's thread in here: it hears nothing, and sends nothing
	const auto held_at = NowUs();
	End(other);
	CHECK(Within(1000, [&] { return Count(Read(log), "rests") == 1; }) && NowUs() < held_at + uint64_t {HELD_MS} * 1000);
	capture.End();
	CHECK(Within(3000, [&] { return Count(Read(log), "taken-at-rest") > 0; }) && Count(Read(log), "taken-while-it-flows") == 0);
	End(gamescope);
}

// PipeWire's library reads by this one, the program's own.
extern "C" __attribute__((used, visibility("default"))) ssize_t recvmsg(int from, msghdr* message, int flags) {
	char name[16] = "";
	if (g_breaks && pthread_getname_np(pthread_self(), name, sizeof(name)) == 0 && std::strcmp(name, "KytyLinkSteam") == 0) {
		errno = ECONNRESET;
		return -1;
	}
	return syscall(SYS_recvmsg, from, message, flags);
}

int main(int count, char** words) {
	CanBeHeld();
	if (count >= 3 && std::strcmp(words[1], "gamescope") == 0) {
		return MadeUp(words[2], {words + 3, words + count}).Run();
	}
	if (count == 2 && std::strcmp(words[1], "consumer") == 0) {
		return Consumer();
	}
	if (count == 3 && std::strcmp(words[1], "holder") == 0) {
		return flock(open(words[2], O_RDONLY | O_CLOEXEC), LOCK_EX) == 0 ? pause() : 1;
	}
	World world;
	if (!world.Begin()) {
		std::printf("LinkSteamTests: skipped: PipeWire's programs are not here\n");
		world.End();
		return 134;
	}
	const char* const only = count == 2 ? words[1] : nullptr;
	const auto        run  = [only](const char* what, auto&& test) {
		if (only != nullptr && std::strcmp(only, what) != 0) {
			return;
		}
		const auto began = NowUs();
		test();
		std::printf("%s: %.1f s\n", what, static_cast<double>(NowUs() - began) / 1e6);
		std::fflush(stdout);
	};
	run("busy", [&] { Busy(world); });
	run("the stopgap for the menu", TheStopgap);
	run("oldest and lost", [&] { OldestAndLost(world); });
	run("pictures and the end", [&] { PicturesAndTheEnd(world); });
	run("killed", [&] { Killed(world); });
	run("hangs", [&] { Hangs(world, false); });
	run("unheard", [&] { Unheard(world); });
	run("answers late", [&] { AnswersLate(world, true); });
	run("answers too late", [&] { AnswersLate(world, false); });
	run("breaks", [&] { Breaks(world); });
	run("beside another", [&] { BesideAnother(world); });
	run("the other goes", [&] { TheOtherGoes(world); });
	run("hdr", [&] { Hdr(world); });
	run("hangs, and PipeWire goes", [&] { Hangs(world, true); }); // the last one: there is none after it
	world.End();
	std::printf("LinkSteamTests: all passed\n");
	return 0;
}
