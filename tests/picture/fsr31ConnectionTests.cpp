// The FSR 3.1 server's end of the connection, with Kyty's own (helperLink) on the other side.
#include "graphics/picture/upscale/fsr31/connection.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"
#include "picture/fakeServer.h"

#include <chrono>
#include <csignal>
#include <cstring>
#include <string>
#include <thread>

#include <pthread.h>
#include <sys/mman.h>

using namespace Picture;
using namespace Picture::Upscale;
using Fsr31::Connection;
using PictureTests::SomeLayout;

namespace {
std::string g_lines;

struct Both { // the two ends of one socket
	Both() {
		int ends[2];
		CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) == 0);
		kyty   = OwnedFd(ends[0]);
		server = Connection(OwnedFd(ends[1]));
		g_lines.clear();
		LogSetSink([](const char* line) { g_lines += std::string(line) + "\n"; });
	}
	~Both() { LogSetSink(nullptr); }
	template <class T>
	void Send(const T& message, size_t bytes = sizeof(T)) const {
		CHECK(send(kyty.Get(), &message, bytes, MSG_NOSIGNAL) == static_cast<ssize_t>(bytes));
	}
	OwnedFd    kyty;
	Connection server {OwnedFd()};
};

ImageFiles SixImages() {
	ImageFiles images;
	for (size_t i = 0; i < images.file.size(); i++) {
		images.file[i]  = OwnedFd(memfd_create("picture-test-image", MFD_CLOEXEC));
		images.bytes[i] = 0x1000 * (i + 1);
		CHECK(ftruncate(images.file[i].Get(), static_cast<off_t>(images.bytes[i])) == 0);
	}
	return images;
}
} // namespace

PICTURE_TEST(Fsr31ConnectionServes) {
	const int files = PictureTests::OpenFiles();
	{
		Both       both;
		HelperLink link(std::move(both.kyty), Network::Fsr31);
		std::thread server([&both] {
			const auto l = both.server.TakeLayout();
			CHECK(l && l->flags == 0x59 && l->r[Wire::kOutput].w == 105 && l->total == 0x123456);
			CHECK(both.server.AnswerLayout(Wire::kStatusOk, SixImages()));
			const auto f = both.server.TakeFrame();
			CHECK(f && f->id == 7 && f->rw == 1280 && f->backend == Wire::kBackendFsr3);
			CHECK(both.server.Answer({Wire::kDoneMagic, 0, 7, 2.5f, 2.0f, 0.5f, 0}));
			CHECK(!both.server.TakeFrame()); // Kyty has closed its end
		});
		{
			HelperLink kyty = std::move(link);
			const auto a    = kyty.Layout(SomeLayout(), 0x59, {}, 5000);
			CHECK(a.end == LayoutEnd::Ok && a.status == 0 && a.runs == Wire::kRunsUnknown);
			for (size_t i = 0; i < a.images.file.size(); i++) {
				CHECK(a.images.bytes[i] == 0x1000 * (i + 1) && lseek(a.images.file[i].Get(), 0, SEEK_END) == static_cast<off_t>(a.images.bytes[i]));
			}
			FrameNumbers n;
			n.render     = {1280, 720};
			const auto f = kyty.Render(7, n, [](uint64_t) { CHECK(false); });
			CHECK(f.end == FrameEnd::Ok && f.gpu_ms_total == 2.5f && f.gpu_ms == 2.0f);
		}
		server.join();
		CHECK(g_lines.empty()); // an orderly end is not worth a line
	}
	CHECK(PictureTests::OpenFiles() == files);
}

PICTURE_TEST(Fsr31ConnectionRefuses) {
	Both       both;
	HelperLink link(std::move(both.kyty), Network::Fsr31);
	ImageFiles some = SixImages(); // (made before one failed)
	some.file[5].Reset();
	std::thread server([&] { CHECK(both.server.TakeLayout() && both.server.AnswerLayout(Wire::kStatusFailed, some)); });
	const auto  a = link.Layout(SomeLayout(), 0, {}, 5000);
	server.join();
	CHECK(a.end == LayoutEnd::Refused && a.status == -1 && !a.images.file[0]);

	Both                  raw; // what is in the message, all of it
	Wire::WireLayoutReply reply;
	std::memset(static_cast<void*>(&reply), 0xaa, sizeof(reply));
	CHECK(raw.server.AnswerLayout(Wire::kStatusFailed, some) && recv(raw.kyty.Get(), &reply, sizeof(reply), 0) == static_cast<ssize_t>(sizeof(reply)));
	CHECK(reply.magic == Wire::kLayoutMagic && reply.status == -1 && reply.size[5] == 0x6000);
	CHECK(reply.runs_magic == 0 && reply.runs == 0 && reply.why[0] == 0); // (it says nothing of what it runs on)
}

PICTURE_TEST(Fsr31ConnectionOtherMessages) {
	const auto layout = [](auto&& send) {
		Both b;
		send(b);
		return !b.server.TakeLayout();
	};
	Wire::WireLayout l {};
	l.magic = Wire::kLayoutMagic, l.count = Wire::kRegions;
	CHECK(!layout([&](Both& b) { b.Send(l); }) && g_lines.empty());
	CHECK(layout([&](Both& b) { b.Send(l, 20); }) && g_lines == "{\"event\":\"fsr3_error\",\"what\":\"layout\",\"got\":20}\n");
	CHECK(layout([&](Both& b) { b.kyty.Reset(); }) && g_lines == "{\"event\":\"fsr3_error\",\"what\":\"layout\",\"got\":0}\n");
	l.count = 5;
	CHECK(layout([&](Both& b) { b.Send(l); }) && !g_lines.empty());
	l.count = Wire::kRegions, l.magic = Wire::kFrameMagic;
	CHECK(layout([&](Both& b) { b.Send(l); }) && !g_lines.empty());

	Both            b;
	Wire::WireFrame f {};
	f.magic = Wire::kFrameMagic;
	b.Send(f);
	CHECK(b.server.TakeFrame() && g_lines.empty());
	b.Send(f, 80);
	CHECK(!b.server.TakeFrame() && g_lines == "{\"event\":\"fsr3_error\",\"what\":\"frame message\",\"got\":80}\n");
	g_lines.clear();
	f.magic = Wire::kPrepMagic; // a frame recorded ahead: only the helper can
	b.Send(f);
	CHECK(!b.server.TakeFrame() && g_lines == "{\"event\":\"fsr3_error\",\"what\":\"frame message\",\"got\":88}\n");

	b.kyty.Reset();
	CHECK(!b.server.AnswerLayout(Wire::kStatusOk, SixImages()) && !b.server.Answer({}));
}

// A signal in the middle of a wait is no answer.
PICTURE_TEST(Fsr31ConnectionSignals) {
	struct sigaction act {}, before {};
	act.sa_handler = [](int) {};
	CHECK(sigaction(SIGUSR1, &act, &before) == 0);
	Both        b;
	std::thread kyty([&b, waits = pthread_self()] {
		for (int i = 0; i < 5; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(8));
			CHECK(pthread_kill(waits, SIGUSR1) == 0);
		}
		Wire::WireFrame f {};
		f.magic = Wire::kFrameMagic;
		b.Send(f);
	});
	CHECK(b.server.TakeFrame().has_value());
	kyty.join();

	// Nor in the middle of the layout's answer, for which there is no room yet.
	int ends[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) == 0);
	OwnedFd    reads(ends[0]);
	int        messages = 0;
	const char full[512] {};
	while (send(ends[1], full, sizeof(full), MSG_DONTWAIT | MSG_NOSIGNAL) > 0) messages++;
	Connection  answers {OwnedFd(ends[1])};
	std::thread later([&, waits = pthread_self()] {
		for (int i = 0; i < 5; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(8));
			CHECK(pthread_kill(waits, SIGUSR1) == 0);
		}
		for (char message[512]; messages > 0; messages--) CHECK(recv(reads.Get(), message, sizeof(message), 0) == sizeof(message));
	});
	CHECK(messages > 0 && answers.AnswerLayout(Wire::kStatusOk, SixImages()));
	later.join();
	Wire::WireLayoutReply reply {};
	CHECK(recv(reads.Get(), &reply, sizeof(reply), 0) == static_cast<ssize_t>(sizeof(reply)) && reply.magic == Wire::kLayoutMagic);
	sigaction(SIGUSR1, &before, nullptr);
}
