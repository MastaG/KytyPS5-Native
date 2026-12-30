// HelixSR's frame generation as Kyty reaches it (framegen/helix/link.h), against a stand-in for its program: a thread that speaks helix/wire.h over the socket. What
// Kyty makes of a program that is late, ends, refuses, or does not go; with KYTY_HLX_FG_PATIENCE and without it.
#include "generators/fakeVulkan.h"
#include "generators/makoWorld.h"
#include "generators/standInProgram.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/framegen/helix/link.h"
#include "picture/check.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>

namespace {

namespace Wire = Picture::FrameGen::Helix::Wire;
using Picture::OwnedFd;
using Picture::FrameGen::Helix::Link;
using Picture::FrameGen::Helix::Settings;

enum class At3 { Answers, Mute, Ends, Refuses, Nonsense }; // what it does at the third picture

class Program final: public StandInProgram::Launched {
public:
	At3                   third    = At3::Answers;
	bool                  listens  = true, opens = true; // it gets so far
	bool                  stuck    = false; // it does not go, whatever it is sent
	std::function<void()> at_third;         // the thread does this first
	std::atomic<bool>     killed {false};

	explicit Program(std::string path): m_path(std::move(path)) { StandInProgram::Next(this); }
	~Program() override {
		Release();
		if (m_thread.joinable()) m_thread.join();
		unlink(m_path.c_str());
		StandInProgram::Next(nullptr);
	}
	void Release() { // it goes after all
		const uint64_t one = 1;
		CHECK(write(m_end.Get(), &one, sizeof(one)) == sizeof(one));
	}
	void Spawn() override {
		CHECK(!m_thread.joinable());
		m_over   = false;
		m_thread = std::thread([this] {
			Run();
			m_over = true;
		});
	}
	bool Exited() override { return m_over; }
	bool Kill() override {
		killed = true;
		if (stuck) return false;
		Release();
		m_thread.join();
		return true;
	}

private:
	void WaitForTheEnd() const {
		pollfd p {m_end.Get(), POLLIN, 0};
		(void)poll(&p, 1, -1);
	}
	bool Next(int socket) const { // false: Kyty has gone from the other end, or it is to end
		std::array<pollfd, 2> p {pollfd {socket, POLLIN, 0}, pollfd {m_end.Get(), POLLIN, 0}};
		(void)poll(p.data(), p.size(), -1);
		return p[1].revents == 0;
	}
	void Run() {
		if (!listens) return WaitForTheEnd();
		OwnedFd     door(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
		sockaddr_un at {};
		at.sun_family = AF_UNIX;
		std::strncpy(at.sun_path, m_path.c_str(), sizeof(at.sun_path) - 1);
		unlink(m_path.c_str());
		CHECK(bind(door.Get(), reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0 && listen(door.Get(), 1) == 0);
		if (!Next(door.Get())) return;
		const OwnedFd kyty(accept4(door.Get(), nullptr, nullptr, SOCK_CLOEXEC));
		Wire::Open    open {};
		if (!Next(kyty.Get()) || recv(kyty.Get(), &open, sizeof(open), 0) != sizeof(open)) return;
		CHECK(open.magic == Wire::kOpenMagic);
		if (!opens) return WaitForTheEnd();
		SendImages(kyty.Get(), open);
		for (int n = 1; Next(kyty.Get()); n++) {
			Wire::Frame f {};
			if (recv(kyty.Get(), &f, sizeof(f), 0) != sizeof(f)) {
				if (stuck) WaitForTheEnd();
				return;
			}
			CHECK(f.magic == Wire::kFrameMagic);
			Wire::Done done {Wire::kDoneMagic, 0, f.id, 1, 2, 0, 0};
			if (n == 3) {
				if (at_third) at_third();
				if (third == At3::Mute) return WaitForTheEnd();
				if (third == At3::Ends) return;
				if (third == At3::Refuses) done.status = -5;
				if (third == At3::Nonsense) done.id++;
			}
			(void)send(kyty.Get(), &done, sizeof(done), MSG_NOSIGNAL);
		}
	}
	static uint64_t Bytes(uint32_t w, uint32_t h) { return uint64_t {(w + 127) / 128} * ((h + 127) / 128) << 16u; } // (of 4 bytes a pixel, as the fake device has them)
	static void SendImages(int socket, const Wire::Open& open) {
		Wire::Opened opened {Wire::kOpenMagic, 0, {}, {}};
		for (uint32_t i = 0; i < Wire::kImages; i++) opened.bytes[i] = i == Wire::kDepth || i == Wire::kMotion ? Bytes(open.gw, open.gh) : Bytes(open.w, open.h);
		std::array<OwnedFd, Wire::kImages> files;
		std::array<int, Wire::kImages>     fds {};
		for (uint32_t i = 0; i < Wire::kImages; i++) {
			files[i] = OwnedFd(::open("/dev/null", O_RDONLY | O_CLOEXEC));
			fds[i]   = files[i].Get();
		}
		alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(fds))> space {};
		iovec  part {&opened, sizeof(opened)};
		msghdr m {};
		m.msg_iov        = &part;
		m.msg_iovlen     = 1;
		m.msg_control    = space.data();
		m.msg_controllen = space.size();
		cmsghdr* const c = CMSG_FIRSTHDR(&m);
		c->cmsg_level    = SOL_SOCKET;
		c->cmsg_type     = SCM_RIGHTS;
		c->cmsg_len      = CMSG_LEN(sizeof(fds));
		std::memcpy(CMSG_DATA(c), fds.data(), sizeof(fds));
		CHECK(sendmsg(socket, &m, MSG_NOSIGNAL) == sizeof(opened));
	}

	const std::string m_path;
	const OwnedFd     m_end {eventfd(0, EFD_CLOEXEC)};
	std::atomic<bool> m_over {false};
	std::thread       m_thread;
};

struct Clock { // Kyty's: it stands still, but for what a test adds, or runs with the real one
	explicit Clock(bool runs) {
		added = 0;
		going = runs;
		Picture::MonoSetSource([] { return 1000 + added.load() + (going ? std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() : 0); });
	}
	~Clock() { Picture::MonoSetSource(nullptr); }
	inline static std::atomic<double> added {0};
	inline static std::atomic<bool>   going {false};
};

struct World {
	Program                        program {GeneratorTests::MakoWorld::Folder() + "/helix.sock"};
	Libs::Graphics::GraphicContext graphics;
	Picture::FrameGen::Errands     errands {[] {}};
	std::shared_ptr<Link>          link;
	uint64_t                       value = 0, id = 0;

	explicit World(bool patient) {
		FakeVulkan::Restart();
		FakeVulkan::Prepare(graphics);
		Settings s;
		s.command = {"stand-in"};
		s.socket  = GeneratorTests::MakoWorld::Folder() + "/helix.sock";
		s.log     = "a file";
		s.patient = patient;
		link      = std::make_shared<Link>(graphics, GeneratorTests::Scheduler(), errands, s);
		link->Start();
		errands.Turn();
		CHECK(link->Ready()); // (PRESENT opens it only then)
	}
	template <class Condition>
	void Until(Condition condition) {
		for (int ms = 0; !condition(); ms++) {
			CHECK(ms < 5000);
			errands.Turn();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	void Open() {
		link->Open({.extent = {1920, 1080}, .planes = {960, 540}}, 0);
		Until([&] { return link->Ready() || link->Failed(); });
	}
	bool Picture() { // there is one; PRESENT is never left waiting, whatever has become of the program
		FakeVulkan::Signal(++value);
		link->Ask(value, {.magic = Wire::kFrameMagic, .id = ++id});
		++value;
		for (int ms = 0; !link->Reached(value); ms++) { // (Await would keep the fake device's lock busy)
			CHECK(ms < 5000);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return !link->Failed();
	}
	void Leave() {
		link->End(0);
		errands.Turn();
		Clock::added = Clock::added + 4; // (it is given 3 s to go)
		Until([&] { return errands.Empty(); });
		CHECK(FakeVulkan::Living() == 0 && FakeVulkan::Broken().empty());
	}
	[[nodiscard]] int End() const { return !link->Failed() ? 0 : link->HowEnded() == Picture::FrameGen::Ended::Late ? 2 : 1; } // 0: none; 1: for good; 2: only late
};

} // namespace

PICTURE_TEST(HelixProgramOnlyLate) {
	const auto end_of = [](At3 third, bool patient) {
		Clock clock(true);
		World w(patient);
		w.program.third = third;
		w.Open();
		CHECK(w.link->Ready() && w.Picture() && w.Picture());
		CHECK(w.Picture() == (third == At3::Answers));
		const int end = w.End();
		w.Leave();
		return end;
	};
	CHECK(end_of(At3::Answers, true) == 0);
	CHECK(end_of(At3::Mute, true) == 2 && end_of(At3::Mute, false) == 1);
	CHECK(end_of(At3::Ends, true) == 1 && end_of(At3::Refuses, true) == 1 && end_of(At3::Nonsense, true) == 1);
}

// It never gets ready, within the minute that it has.
PICTURE_TEST(HelixProgramThatDoesNotStart) {
	for (const bool patient: {true, false}) {
		for (const bool listens: {true, false}) {
			Clock clock(false);
			World w(patient);
			w.program.listens = listens;
			w.program.opens   = false;
			w.link->Open({.extent = {1920, 1080}, .planes = {960, 540}}, 0);
			for (int i = 0; i < 50; i++) {
				w.errands.Turn();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			Clock::added = 59;
			w.errands.Turn();
			CHECK(!w.link->Failed());
			Clock::added = 122;
			w.errands.Turn();
			CHECK(w.End() == (patient ? 2 : 1));
			w.link->End(0);
			w.errands.Turn();
			Clock::added = 130;
			w.Until([&] { return w.errands.Empty(); });
			CHECK(w.program.killed);
		}
	}
}

// The clock ran on while the whole machine stood still: the answer has its second once more, but once.
PICTURE_TEST(HelixProgramAfterAStandstill) {
	for (const bool patient: {true, false}) {
		for (const int times: {1, 2}) {
			Clock clock(false);
			World w(patient);
			w.program.at_third = [times] {
				for (int i = 0; i < times; i++) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100)); // (Kyty waits by now)
					Clock::added = Clock::added + 1.5;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			};
			w.Open();
			CHECK(w.Picture() && w.Picture());
			if (patient) {
				CHECK(w.Picture() == (times == 1) && w.End() == (times == 1 ? 0 : 2));
			} else {
				CHECK(w.Picture()); // (one look of a second by the machine's clock, which did not jump here)
			}
			w.Leave();
		}
	}
}

// One that does not go, whatever it is sent, is known to be there until its end of the socket is closed: no second one is started meanwhile (Stage::Ask).
PICTURE_TEST(HelixProgramThatDoesNotGo) {
	for (const bool patient: {true, false}) {
		Clock clock(false);
		World w(patient);
		w.program.stuck = true;
		w.Open();
		CHECK(w.Picture());
		w.link->End(0);
		w.errands.Turn();
		CHECK(!w.program.killed && !w.errands.HasLeft());
		Clock::added = 3.1;
		w.errands.Turn();
		CHECK(w.program.killed && w.errands.Empty() && w.errands.HasLeft() == patient && FakeVulkan::Living() == 0);
		w.program.Release();
		w.Until([&] { return !w.errands.HasLeft(); });
	}
}
