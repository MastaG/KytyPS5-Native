#include "graphics/picture/upscale/helperLink.h"
#include "picture/check.h"
#include "picture/fakeServer.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>

#include <pthread.h>
#include <sys/time.h>

using namespace Picture;
using namespace Picture::Upscale;
using PictureTests::FakeServer;
using PictureTests::SomeLayout;

namespace PictureTests {
int OpenFiles() {
	return static_cast<int>(std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator()));
}
} // namespace PictureTests

namespace {
constexpr int kSoonMs = 40;

FrameNumbers SomeNumbers() {
	FrameNumbers n;
	n.jitter[0] = 0.25f, n.jitter[1] = -0.5f;
	n.motion_scale[0] = 3, n.motion_scale[1] = -4;
	n.render = {1280, 720}, n.output = {2560, 1440};
	n.frame_ms = 16.5f, n.pre_exposure = 1.5f, n.reset = 1;
	n.near_plane = 0.1f, n.far_plane = 900, n.fov_y = 1.25f, n.metres_per_unit = 0.01f;
	n.sharpen = 1, n.sharpness = 0.75f;
	return n;
}
const std::function<void(uint64_t)> kNoNote = [](uint64_t) { CHECK(false); };

// A link whose server has laid out; what it takes from Kyty until then is checked in its own test.
struct Connected {
	explicit Connected(Kind kind = Kind::Hlx, const Pipelining& asks = {}, std::function<std::optional<uint64_t>()> read_full_us = {})
	    : link(std::move(server.kyty), kind, std::move(read_full_us)) {
		server.Reply(FakeServer::Accepts());
		CHECK(link.Layout(SomeLayout(), 0, asks, 1000).end == LayoutEnd::Ok);
		(void)server.Take<Wire::WireLayout>();
	}
	// The trial has come back, with a note (of a server that takes fences).
	void TryOut() {
		server.Note(0, 2);
		server.Done(0);
		CHECK(link.Trial({}, 1000).end == FrameEnd::Ok);
		(void)server.Take<Wire::WireFrame>();
	}
	FakeServer server;
	HelperLink link;
};
} // namespace

PICTURE_TEST(LinkFrameMessage) {
	const auto f = Encode(7, SomeNumbers(), Kind::HlxDlss, Wire::kPrepMagic);
	CHECK(f.magic == Wire::kPrepMagic && f.reset == 1 && f.id == 7 && f.rw == 1280 && f.rh == 720 && f.ow == 2560 && f.oh == 1440);
	CHECK(f.jitter[0] == 0.25f && f.jitter[1] == -0.5f && f.mv_scale[0] == 3 && f.mv_scale[1] == -4 && f.pre_exposure == 1.5f && f.frame_ms == 16.5f);
	CHECK(f.camera_near == 0.1f && f.camera_far == 900 && f.fov_y == 1.25f && f.meters_per_unit == 0.01f && f.sharpen == 1 && f.sharpness == 0.75f);
	CHECK(f.backend == Wire::kBackendHlxDlss && f.pad == 0);
	CHECK(Of(Kind::Hlx).backend == 0 && Of(Kind::HlxFull).backend == 0 && Of(Kind::Fsr3).backend == 2);
}

PICTURE_TEST(LinkLayout) {
	struct Case {
		Pipelining asks;
		uint32_t   pad;
	};
	for (const Case& c: {Case {{}, 0}, Case {{.prerecord = true}, 1}, Case {{.early_release = true}, 1}, Case {{.early_start = true}, 3}}) {
		FakeServer server;
		HelperLink link(std::move(server.kyty), Kind::Hlx);
		server.Reply(FakeServer::Accepts(Wire::kRunsD3d12, "no device"));
		const auto a = link.Layout(SomeLayout(), 0x59, c.asks, 1000);
		CHECK(a.end == LayoutEnd::Ok && a.err == 0 && a.runs == Wire::kRunsD3d12 && a.runs_why == "no device");
		for (size_t i = 0; i < Wire::kRegions; i++) CHECK(a.images.file[i] && a.images.bytes[i] == 0x1000u * (i + 1));
		const auto l = server.Take<Wire::WireLayout>();
		CHECK(l.magic == Wire::kLayoutMagic && l.count == 6 && l.total == 0x123456 && l.flags == 0x59 && l.pad == c.pad);
		for (uint32_t i = 0; i < Wire::kRegions; i++) {
			const auto& r = l.r[i];
			CHECK(r.offset == 0x10000u * i && r.w == 100 + i && r.h == 50 + i && r.pitch == 128 + i && r.format == 20 + i && r.bpp == 1 + i && r.pad == 0);
		}
	}
}

PICTURE_TEST(LinkLayoutRefused) {
	const auto answer = [](auto&& serve) {
		FakeServer server;
		HelperLink link(std::move(server.kyty), Kind::Hlx);
		serve(server);
		return link.Layout(SomeLayout(), 0, {}, kSoonMs);
	};
	const int  files   = PictureTests::OpenFiles();
	const auto accepts = FakeServer::Accepts();
	auto       refuses = accepts;
	refuses.status     = -3;
	auto unknown       = accepts;
	unknown.runs_magic = 0;

	LayoutAnswer a = answer([&](FakeServer& s) { s.Reply(accepts, Wire::kLayoutReplyV1); }); // an older helper
	CHECK(a.end == LayoutEnd::Ok && a.runs == Wire::kRunsUnknown && a.runs_why.empty() && a.images.bytes[5] == 0x6000 && a.images.file[5]);
	a = answer([&](FakeServer& s) { s.Reply(unknown); }); // the server in this process
	CHECK(a.end == LayoutEnd::Ok && a.runs == Wire::kRunsUnknown);
	a = answer([&](FakeServer& s) { s.Reply(refuses); });
	CHECK(a.end == LayoutEnd::Refused && a.status == -3 && std::string(Name(a.end)) == "layout_status");
	a = answer([&](FakeServer& s) { s.Reply(accepts, sizeof(accepts), 0); });
	CHECK(a.end == LayoutEnd::BadReply && std::string(Name(a.end)) == "layout_reply");
	a = answer([&](FakeServer& s) { s.Reply(accepts, sizeof(accepts) - 4); });
	CHECK(a.end == LayoutEnd::BadReply);
	a = answer([&](FakeServer& s) { s.Reply(refuses, 8); }); // (too short to say anything, a refusal too)
	CHECK(a.end == LayoutEnd::BadReply);
	for (auto other: {accepts, refuses}) { // another program's answer, or a message out of turn
		other.magic = Wire::kDoneMagic;
		a           = answer([&](FakeServer& s) { s.Reply(other); });
		CHECK(a.end == LayoutEnd::BadReply && std::string(Name(a.end)) == "layout_reply");
	}
	a = answer([](FakeServer& s) { s.own.Reset(); });
	CHECK(a.end == LayoutEnd::Send && a.err == EPIPE && std::string(Name(a.end)) == "layout_send");
	a = answer([](FakeServer& s) { shutdown(s.own.Get(), SHUT_WR); });
	CHECK(a.end == LayoutEnd::Closed && a.err == 0 && std::string(Name(a.end)) == "closed");
	a = answer([](FakeServer&) {});
	CHECK(a.end == LayoutEnd::Timeout && a.err == EAGAIN && std::string(Name(a.end)) == "layout_timeout");
	a = {};
	CHECK(PictureTests::OpenFiles() == files);
}

PICTURE_TEST(LinkFrameLimits) {
	Connected c;
	for (const uint64_t id: {1u, 2u}) {
		c.server.Note(id);
		c.server.Done(id, 0, 3.0f);
		const auto a = c.link.Render(id, SomeNumbers(), [&](uint64_t noted) { CHECK(noted == id); });
		CHECK(a.end == FrameEnd::Ok && a.gpu_ms == 3.0f && a.gpu_ms_total == 4.0f && a.reply_id == id && a.status == 0 && a.err == 0);
		CHECK(a.first == (id == 1) && a.limit_ms == 500);
		CHECK(c.link.TakesPrepared() && !c.link.TakesFence());
		CHECK(c.server.Take<Wire::WireFrame>().magic == Wire::kFrameMagic);
	}
}

PICTURE_TEST(LinkFrameFails) {
	const auto answer = [](auto&& serve) {
		Connected c;
		c.TryOut();
		serve(c.server);
		const FrameAnswer a = c.link.Render(5, {}, [](uint64_t) {});
		CHECK(a.limit_ms == 500);
		return a;
	};
	const auto is = [](const FrameAnswer& a, FrameEnd end, const char* name) { return a.end == end && std::string(Name(a.end)) == name; };
	FrameAnswer a = answer([](FakeServer& s) { // two late answers to frames given up, then its own
		s.Done(3);
		s.Done(4, -1);
		s.Done(5);
	});
	CHECK(is(a, FrameEnd::Ok, "ok") && a.reply_id == 5);
	a = answer([](FakeServer& s) { s.Done(5, -7); });
	CHECK(is(a, FrameEnd::Refused, "status") && a.status == -7 && a.reply_id == 5 && a.err == 0);
	a = answer([](FakeServer& s) { s.Done(6); });
	CHECK(is(a, FrameEnd::OtherFrame, "other_frame") && a.reply_id == 6);
	a = answer([](FakeServer& s) { s.Send(Wire::WireDone {}); });
	CHECK(is(a, FrameEnd::BadReply, "bad_reply"));
	a = answer([](FakeServer& s) { s.Send(Wire::WireDone {Wire::kDoneMagic, 0, 5, 0, 0, 0, 0}, 28); });
	CHECK(is(a, FrameEnd::BadReply, "bad_reply"));
	a = answer([](FakeServer& s) { shutdown(s.own.Get(), SHUT_WR); });
	CHECK(is(a, FrameEnd::Closed, "closed") && a.err == 0);
	a = answer([](FakeServer& s) { s.own.Reset(); });
	CHECK(is(a, FrameEnd::Send, "send") && a.err == EPIPE);
	a = answer([](FakeServer& s) { s.Note(5); }); // submitted, but never done
	CHECK(is(a, FrameEnd::Timeout, "timeout") && a.err == EAGAIN && a.waited_ms >= 490 && a.waited_ms < 5000);
}

// A server that says something all the time, but nothing about this frame: that does not make the wait longer, nor do signals.
PICTURE_TEST(LinkFrameLimitIsTheFrames) {
	struct sigaction act {}, before {};
	act.sa_handler = [](int) {};
	CHECK(sigaction(SIGUSR1, &act, &before) == 0);
	Connected c;
	c.TryOut();
	std::thread server([&c, waits = pthread_self()] {
		for (int i = 0; i < 8; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			if (i % 2 == 0) {
				c.server.Note(5);
			} else {
				c.server.Done(4);
			}
			CHECK(pthread_kill(waits, SIGUSR1) == 0);
		}
	});
	const FrameAnswer a = c.link.Render(5, {}, [](uint64_t) {});
	server.join();
	sigaction(SIGUSR1, &before, nullptr);
	CHECK(a.end == FrameEnd::Timeout && a.waited_ms >= 490 && a.waited_ms < 900);
}

// The limit passes while Kyty is at the server's note. For a socket no time left at all is no limit: the wait must still end.
PICTURE_TEST(LinkFrameLimitPassesAtANote) {
	static double now = 0;
	Connected     c;
	c.TryOut();
	now = 100;
	MonoSetSource([] { return now; });
	std::atomic<bool> answered {false};
	std::thread       watch([&] { // (so that a wait without an end is a failure of this test, not its end)
        for (int i = 0; i < 2000 && !answered; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        shutdown(c.server.own.Get(), SHUT_WR);
	});
	c.server.Note(5);
	const FrameAnswer a = c.link.Render(5, {}, [](uint64_t) { now += HelperLink::kFrameMs / 1e3; });
	answered            = true;
	watch.join();
	MonoSetSource(nullptr);
	CHECK(a.end == FrameEnd::Timeout && a.err == EAGAIN && a.waited_ms == HelperLink::kFrameMs);
}

// A server that sends notes, or answers to frames given up, without pause: there is always another message, so no wait of the socket's ever runs out.
PICTURE_TEST(LinkFrameLimitInAFlood) {
	constexpr int kMessages = 100, kEachMs = 10; // twice what the limit has room for
	for (const bool notes: {true, false}) {
		static double now = 0;
		Connected     c;
		c.TryOut();
		for (int i = 0; i < kMessages; i++) {
			if (notes) {
				c.server.Note(5);
			} else {
				c.server.Done(4);
			}
		}
		c.server.Done(5); // (its answer comes too late)
		MonoSetSource([] { return now += kEachMs / 2e3; }); // (two looks at the clock for a message)
		int               noted = 0;
		const FrameAnswer a     = c.link.Render(5, {}, [&](uint64_t) { noted++; });
		MonoSetSource(nullptr);
		CHECK(a.end == FrameEnd::Timeout && a.err == EAGAIN && a.waited_ms >= HelperLink::kFrameMs && a.waited_ms < HelperLink::kFrameMs + 3 * kEachMs);
		CHECK(!notes || (noted > 0 && noted < kMessages));
	}
}

// Signals come while nothing else does, and then the answer: it is taken.
PICTURE_TEST(LinkFrameSignals) {
	struct sigaction act {}, before {};
	act.sa_handler = [](int) {};
	CHECK(sigaction(SIGUSR1, &act, &before) == 0);
	Connected c;
	c.TryOut();
	std::thread server([&c, waits = pthread_self()] {
		for (int i = 0; i < 5; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			CHECK(pthread_kill(waits, SIGUSR1) == 0);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		c.server.Done(5);
	});
	const FrameAnswer a = c.link.Render(5, {}, kNoNote);
	server.join();
	sigaction(SIGUSR1, &before, nullptr);
	CHECK(a.end == FrameEnd::Ok && a.reply_id == 5);
}

// The trial is a frame as any other to the server, but has the time that building the network takes. The game's first is still to come after it.
PICTURE_TEST(LinkTrial) {
	Connected   c;
	std::thread server([&] {
		const auto f = c.server.Take<Wire::WireFrame>(nullptr, 0);
		CHECK(f.magic == Wire::kFrameMagic && f.id == 0 && f.rw == 1280 && f.oh == 1440 && f.reset == 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(700)); // (longer than a frame of the game's has)
		c.server.Note(0, 2);
		c.server.Done(0, 0, 7.0f);
	});
	const FrameAnswer t = c.link.Trial(SomeNumbers(), HelperLink::kTrialMs);
	server.join();
	CHECK(t.end == FrameEnd::Ok && t.gpu_ms == 7.0f && t.limit_ms == 15000 && t.waited_ms >= 700 && c.link.TakesPrepared() && c.link.TakesFence());
	c.server.Done(1, 1);
	CHECK(c.link.Render(1, {}, kNoNote).first); // (it has failed: the next one is a first one too)
	c.server.Done(2);
	CHECK(c.link.Render(2, {}, kNoNote).first);
	c.server.Done(3);
	CHECK(!c.link.Render(3, {}, kNoNote).first);
}

// A frame was given up. Until its answer is in the server gets no other, for it would hold the game's GPU as long again; then it goes on.
PICTURE_TEST(LinkIsBehind) {
	Connected c;
	c.TryOut();
	CHECK(c.link.Render(5, {}, kNoNote).end == FrameEnd::Timeout && c.link.IsBehind());
	(void)c.server.Take<Wire::WireFrame>();
	const double began = MonoSec();
	CHECK(c.link.Prepare(6, {}));
	(void)c.server.Take<Wire::WireFrame>();
	for (const uint64_t id: {6, 7}) {
		const FrameAnswer a = c.link.Render(id, {}, kNoNote);
		CHECK(a.end == FrameEnd::Behind && std::string(Name(a.end)) == "behind" && !c.link.HasPrepared());
	}
	CHECK(MonoSec() - began < 0.3 && c.server.Take<Wire::WireGo>().cancel == 1 && c.server.Nothing());
	c.server.Note(5); // (the answer lies behind a note)
	c.server.Done(5);
	c.server.Done(8);
	CHECK(c.link.Render(8, {}, [](uint64_t noted) { CHECK(noted == 5); }).end == FrameEnd::Ok && !c.link.IsBehind() && c.server.Take<Wire::WireFrame>().id == 8);

	// It is the trial that follows: the answer to the frame before it is not taken for its own, unless the server has failed at that.
	for (const int32_t status: {int32_t {Wire::kStatusOk}, int32_t {Wire::kStatusFailed}}) {
		Connected again;
		again.TryOut();
		CHECK(again.link.Render(5, {}, kNoNote).end == FrameEnd::Timeout);
		again.server.Done(5, status);
		again.server.Done(0);
		const FrameAnswer a = again.link.Trial({}, 1000);
		CHECK(a.end == (status == Wire::kStatusOk ? FrameEnd::Ok : FrameEnd::Refused) && a.reply_id == (status == Wire::kStatusOk ? 0 : 5) && !again.link.IsBehind());
	}
	Connected skips; // a server that says nothing of it, but answers the trial, has it behind it
	skips.TryOut();
	CHECK(skips.link.Render(5, {}, kNoNote).end == FrameEnd::Timeout);
	skips.server.Done(0);
	CHECK(skips.link.Trial({}, 1000).end == FrameEnd::Ok && !skips.link.IsBehind());
	Connected gone; // and one that has ended is not behind
	gone.TryOut();
	CHECK(gone.link.Render(5, {}, kNoNote).end == FrameEnd::Timeout);
	shutdown(gone.server.own.Get(), SHUT_WR);
	CHECK(gone.link.Render(6, {}, kNoNote).end == FrameEnd::Closed);
}

// What the answer says of the wait: nothing where the machine ran, and that Kyty itself stood still where it did. A second wait for the same trial counts from its begin.
PICTURE_TEST(LinkSaysWhatStoodStill) {
	Connected c;
	c.TryOut();
	const FrameAnswer ran = c.link.Render(5, {}, kNoNote);
	CHECK(ran.end == FrameEnd::Timeout && ran.stood_still.late_ms < 250 && !Common::Standstill {.late_ms = ran.stood_still.late_ms}.Explains(ran.waited_ms));

	static std::atomic<double> now {100};
	MonoSetSource([] { return now.load(); });
	Connected   stops;
	std::thread freezes([] {
		std::this_thread::sleep_for(std::chrono::milliseconds(150)); // (in the second piece of the wait)
		now = 130;
	});
	const FrameAnswer stood = stops.link.Trial({}, 1000);
	freezes.join();
	CHECK(stood.end == FrameEnd::Timeout && stood.waited_ms == 30000 && stood.stood_still.late_ms > 29000 && stood.stood_still.Explains(stood.waited_ms));
	(void)stops.server.Take<Wire::WireFrame>();
	stops.server.Done(0);
	now = 131;
	const FrameAnswer after = stops.link.AwaitTrial(1000);
	CHECK(after.end == FrameEnd::Ok && after.waited_ms == 31000 && stops.server.Nothing());
	MonoSetSource(nullptr);

	// Memory, through the wait itself: the kernel's sum rises by 350 ms while a frame is waited for its 500; and what it rose by before is not of this frame.
	static std::atomic<uint64_t> full {7'000'000};
	Connected                    waits(Kind::Hlx, {}, [] { return std::optional<uint64_t>(full); });
	waits.TryOut();
	full += 9'000'000;
	std::this_thread::sleep_for(std::chrono::milliseconds(30)); // (a wait reads it anew after 20)
	std::thread       stalls([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        full += 350'000;
	});
	const FrameAnswer swaps = waits.link.Render(5, {}, kNoNote);
	stalls.join();
	CHECK(swaps.end == FrameEnd::Timeout && swaps.stood_still.full_stall_ms == 350);
}

// No frame of the game's has more than half a second, whatever its size: what builds a network is a trial (Session::AskBuild).
PICTURE_TEST(LinkFirstFrameInAnotherSize) {
	for (const Kind kind: {Kind::HlxDlss, Kind::Hlx, Kind::Fsr3}) {
		Connected c(kind);
		c.server.Done(0);
		CHECK(c.link.Trial(SomeNumbers(), 1000).end == FrameEnd::Ok);
		FrameNumbers n = SomeNumbers();
		n.render       = {1600, 900};
		c.server.Done(1);
		CHECK(c.link.Render(1, n, kNoNote).limit_ms == HelperLink::kFrameMs);
		c.server.Done(0);
		CHECK(c.link.Trial(n, 1000).end == FrameEnd::Ok); // between two frames, as at the start
		c.server.Done(2);
		CHECK(c.link.Render(2, n, kNoNote).limit_ms == HelperLink::kFrameMs);
	}
}

PICTURE_TEST(LinkPrepared) {
	Connected c;
	c.TryOut();
	CHECK(!c.link.HasPrepared() && !c.link.Prepared(0));
	CHECK(c.link.Prepare(2, SomeNumbers()) && c.link.HasPrepared() && c.link.Prepared(2) && !c.link.Prepared(3));
	CHECK(!c.link.Prepare(3, {})); // one at a time
	CHECK(c.server.Take<Wire::WireFrame>().magic == Wire::kPrepMagic && c.server.Nothing());

	// Its turn: a word starts it.
	c.server.Done(2);
	CHECK(c.link.Render(2, {}, kNoNote).end == FrameEnd::Ok && !c.link.HasPrepared());
	auto go = c.server.Take<Wire::WireGo>();
	CHECK(go.magic == Wire::kGoMagic && go.cancel == 0 && go.id == 2 && c.server.Nothing());

	// Another frame's turn: dropped, and that one is sent whole.
	CHECK(c.link.Prepare(4, {}));
	(void)c.server.Take<Wire::WireFrame>();
	c.server.Done(3);
	CHECK(c.link.Render(3, {}, kNoNote).end == FrameEnd::Ok && !c.link.HasPrepared());
	go = c.server.Take<Wire::WireGo>();
	CHECK(go.magic == Wire::kGoMagic && go.cancel == 1 && go.id == 4);
	const auto f = c.server.Take<Wire::WireFrame>();
	CHECK(f.magic == Wire::kFrameMagic && f.id == 3 && c.server.Nothing());

	c.link.DropPrepared();
	CHECK(c.server.Nothing()); // there was none
}

PICTURE_TEST(LinkStartsOnFence) {
	Connected c;
	c.TryOut();
	int ends[2];
	CHECK(pipe(ends) == 0);
	const OwnedFd fence(ends[0]), other(ends[1]);
	CHECK(c.link.TakesFence() && !c.link.StartOnFence(2, fence.Get()) && c.server.Nothing()); // not prepared
	CHECK(c.link.Prepare(2, {}));
	(void)c.server.Take<Wire::WireFrame>();
	CHECK(c.link.StartOnFence(2, fence.Get()) && !c.link.StartOnFence(2, fence.Get()));
	OwnedFd    sent;
	const auto go = c.server.Take<Wire::WireGo>(&sent);
	CHECK(go.magic == Wire::kGoFenceMagic && go.cancel == 0 && go.id == 2 && sent && c.server.Nothing());

	CHECK(!c.link.TakeNote(2, kSoonMs)); // none came
	c.server.Note(3);
	CHECK(!c.link.TakeNote(2, kSoonMs)); // not this one's, and it stays
	int notes = 0;
	c.server.Done(2);
	CHECK(c.link.Render(2, {}, [&](uint64_t noted) { notes += noted == 3; }).end == FrameEnd::Ok && notes == 1);
	CHECK(c.server.Nothing()); // it had been started: nothing more is said to the server

	CHECK(c.link.Prepare(4, {}) && c.link.StartOnFence(4, fence.Get()));
	c.server.Note(4);
	CHECK(c.link.TakeNote(4, kSoonMs) && !c.link.TakeNote(4, 0)); // taken
}

// A signal in the middle of a wait is no answer, and does not make the wait longer.
PICTURE_TEST(LinkSignals) {
	struct sigaction act {}, before {};
	act.sa_handler = [](int) {};
	CHECK(sigaction(SIGALRM, &act, &before) == 0);
	const itimerval every {{0, 7000}, {0, 7000}}, off {};
	{
		Connected c;
		c.TryOut();
		FakeServer quiet;
		HelperLink waiting(std::move(quiet.kyty), Kind::Hlx);
		setitimer(ITIMER_REAL, &every, nullptr);
		const double began = MonoSec();
		const auto   a     = waiting.Layout(SomeLayout(), 0, {}, 150);
		const double took  = MonoSec() - began;
		setitimer(ITIMER_REAL, &off, nullptr);
		CHECK(a.end == LayoutEnd::Timeout && took >= 0.14 && took < 1.0);
	}
	sigaction(SIGALRM, &before, nullptr);
}
