#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/socket.h>

using namespace Picture;
using Upscale::Fsr31::Host;

namespace {
constexpr double  kSoon = 0.03, kLong = 20.0;
std::atomic<int>  g_serving, g_served, g_most, g_stopped, g_gave_up;
std::atomic<bool> g_held; // a server that takes its time once Kyty has gone

template <class Done>
bool Soon(Done done) {
	for (int i = 0; i < 5000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}

void Serve(OwnedFd socket, const Upscale::Fsr31::Settings& settings) {
	CHECK(settings.graphics_queue && settings.timing_csv == "here");
	const int now = ++g_serving;
	if (now > g_most) g_most = now;
	char name[16] {};
	pthread_getname_np(pthread_self(), name, sizeof(name));
	CHECK(std::string(name) == "kyty_fsr3");
	for (char byte; recv(socket.Get(), &byte, 1, 0) > 0;) CHECK(send(socket.Get(), &byte, 1, MSG_NOSIGNAL) == 1);
	while (g_held) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	g_serving--;
	g_served++;
}

struct Watched {
	Watched() {
		g_serving = g_served = g_most = g_stopped = g_gave_up = 0;
		g_held                                                = false;
		LogSetSink([](const char* line) {
			if (std::string(line) == R"({"event":"fsr3_stopped"})") g_stopped++;
			if (std::string(line) == R"({"event":"fsr3_error","what":"server did not stop","timeout_s":0.0})") g_gave_up++;
		});
	}
	~Watched() { LogSetSink(nullptr); }
	Host host {Serve, {.graphics_queue = true, .timing_csv = "here"}};
};
} // namespace

PICTURE_TEST(Fsr31HostServes) {
	Watched w;
	CHECK(w.host.Join(0)); // nothing to wait for
	OwnedFd   kyty(w.host.Start());
	int       type = 0;
	socklen_t size = sizeof(type);
	CHECK(kyty && getsockopt(kyty.Get(), SOL_SOCKET, SO_TYPE, &type, &size) == 0 && type == SOCK_SEQPACKET);
	CHECK((fcntl(kyty.Get(), F_GETFD) & FD_CLOEXEC) != 0);
	char byte = 'k';
	CHECK(send(kyty.Get(), &byte, 1, MSG_NOSIGNAL) == 1 && recv(kyty.Get(), &byte, 1, 0) == 1 && byte == 'k' && g_served == 0);
	kyty.Reset();
	CHECK(w.host.Join(kLong) && g_served == 1 && g_stopped == 1 && g_gave_up == 0);
	CHECK(w.host.Join(0) && g_stopped == 1);
}

// The next server starts when the former one has given its memory back, not when it was told to.
PICTURE_TEST(Fsr31HostOneAtATime) {
	Watched w;
	g_held = true;
	OwnedFd(w.host.Start()).Reset();
	std::thread later([] {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		g_held = false;
	});
	OwnedFd next(w.host.Start());
	CHECK(next && g_served == 1 && g_stopped == 1);
	later.join();
	next.Reset();
	CHECK(w.host.Join(kLong) && g_served == 2 && g_most == 1);
}

// One that was given up ends on its own, and its end is not taken for the next one's.
PICTURE_TEST(Fsr31HostLateEnd) {
	Watched w;
	g_held = true;
	OwnedFd(w.host.Start()).Reset();
	CHECK(!w.host.Join(kSoon) && g_gave_up == 1 && w.host.Join(0));
	OwnedFd next(w.host.Start());
	CHECK(Soon([] { return g_serving == 2; }));
	g_held = false;
	CHECK(Soon([] { return g_stopped == 1; }));
	CHECK(!w.host.Join(kSoon) && g_gave_up == 2 && g_served == 1); // (it still serves)
	next.Reset();
	CHECK(Soon([] { return g_stopped == 2; }));
}

// The start's thread and the worker at once: for the thread checker.
PICTURE_TEST(Fsr31HostTwoCallers) {
	Watched           w;
	std::atomic<bool> over {false};
	std::thread       worker([&] {
		while (!over) CHECK(w.host.Join(kLong));
	});
	for (int i = 0; i < 100; i++) OwnedFd(w.host.Start()).Reset();
	over = true;
	worker.join();
	CHECK(w.host.Join(kLong) && g_served == 100 && g_most == 1 && g_gave_up == 0);
}
