#include "graphics/picture/upscale/frameWorker.h"
#include "picture/check.h"
#include "picture/fakeSession.h"

#include <algorithm>
#include <cerrno>
#include <functional>
#include <limits>
#include <string>

using namespace PictureTests;
using Picture::Gpu::SetId;

namespace {
constexpr std::chrono::milliseconds kNow {0};

// The worker with everything round it, turned by hand: what the hooks see comes to Notes.
struct Desk {
	Desk(const Pipelining& pipelining = {}): f(External(), pipelining), worker(f.session, f.page, Hooks(), pipelining, false) {
		One() = this;
		if (pipelining.prerecord || pipelining.early_start || pipelining.early_release) f.trial_note = pipelining.early_start ? 2 : 0;
		CHECK(f.Start());
		Notes::The().Take();
	}
	~Desk() { One() = nullptr; }
	static HelperPaths External() {
		HelperPaths p;
		p.external_socket = SocketPath();
		return p;
	}
	static Desk*& One() {
		static Desk* one = nullptr;
		return one;
	}
	static FrameWorker::Hooks Hooks() {
		return {.between_frames     = [] {
			        const auto use = [] { return One()->worker.ImagesUse(); };
			        One()->f.session.StopWhenDrained(use);
			        One()->f.session.BuildWhenServed(use);
		        },
		        .way                = [] { return One()->way; },
		        .complete           = [](FrameNumbers& n) { n.sharpness = One()->sharpness; },
		        .inputs_done        = [](const OwedFrame& o, bool reached) { Notes::Add((reached ? "inputs " : "no inputs ") + std::to_string(o.id)); },
		        .withdrawn          = [](const OwedFrame& o) { Notes::Add("withdrawn " + std::to_string(o.id)); },
		        .served             = [](const OwedFrame& o, const FrameAnswer& a) { Notes::Add("served " + std::to_string(o.id) + " " + Name(a.end)); },
		        .wake_held          = [] { One()->Opened(); },
		        .writer_fence       = [](int) { return dup(One()->fence); },
		        .graphics_waits_for = [](int) { Notes::Add("ring waits"); return One()->ring_waits; }};
	}
	// A gate has opened: its flags have to be there already.
	void Opened() {
		for (uint32_t slot = 0; slot < Picture::Gpu::kSlots; slot++) {
			const uint32_t id = worker.GateWords()[slot];
			if (id == seen[slot]) continue;
			seen[slot]         = id;
			const uint32_t yes = *f.page.Table(SetId::Flags, slot), no = *f.page.Table(SetId::FailFlags, slot);
			CHECK(yes + no == 1 && id % Picture::Gpu::kSlots == slot);
			Notes::Add("gate " + std::to_string(id) + (yes != 0 ? " picture" : " none"));
			return;
		}
		Notes::Add("gate again");
	}
	void Owe(uint64_t id, const std::function<void(OwedFrame&)>& how = [](OwedFrame&) {}) {
		auto o = std::make_shared<OwedFrame>();
		o->id  = id;
		how(*o);
		worker.Owe(o);
	}
	void Do() { // all that is queued
		for (int i = 0; i < 8; i++) worker.Turn(kNow);
	}
	// Frame `id` from its commands to its picture.
	void Play(uint64_t id) {
		Owe(id);
		f.server->Note(id, 2);
		f.server->Done(id);
		worker.InputsDone(id, true);
		Do();
		f.server->TakeAll();
	}
	// The flags as the last opening left them.
	[[nodiscard]] bool Picture(uint64_t id) const { return *f.page.Table(SetId::Flags, static_cast<uint32_t>(id % Picture::Gpu::kSlots)) != 0; }

	FakeSession f;
	FrameWorker worker;
	Way         way        = Way::Upscale;
	float       sharpness  = 0;
	int         fence      = -1;
	bool        ring_waits = true;
	uint32_t    seen[Picture::Gpu::kSlots] {};
};
struct Pipe { // its read end is a fence: signalled once something was written
	Pipe() { CHECK(pipe(ends) == 0); }
	~Pipe() {
		close(ends[0]);
		close(ends[1]);
	}
	void Signal() const { CHECK(write(ends[1], "", 1) == 1); }
	int  ends[2];
};
constexpr Pipelining kAll {.prerecord = true, .early_start = true, .early_release = true};
} // namespace

PICTURE_TEST(WorkerServes) {
	Desk d;
	d.sharpness = 0.5f;
	d.Owe(1, [](OwedFrame& o) { o.numbers.render = {1280, 720}; });
	CHECK(d.worker.Find(1) != nullptr && d.worker.ImagesUse() == ImageUse::Frames && d.worker.Find(2) == nullptr);
	d.Do();
	CHECK(Notes::The().Take().empty()); // its inputs are not there
	g_now += 5; // (what follows counts as a use of the images)
	d.f.server->Done(1, 0, 2.5f);
	d.worker.InputsDone(1, true);
	d.worker.InputsDone(1, true); // (nothing is owed for it by then)
	d.Do();
	CHECK(Notes::The().Take() == "inputs 1, hlx_first_frame, hlx, gate 1 picture, served 1 ok");
	CHECK(g_last_line == "{\"event\":\"hlx\",\"invocation\":1,\"ok\":1,\"frames\":1,\"failures\":0,\"roundtrip_ms_mean\":0.000,\"roundtrip_ms_max\":0.000,"
	                     "\"gpu_ms_total_mean\":3.500,\"gpu_ms_hlx_mean\":2.500,\"render\":[1280,720],\"output\":[0,0]}");
	const auto sent = d.f.server->Take<Wire::WireFrame>();
	CHECK(sent.id == 1 && sent.rw == 1280 && sent.sharpness == 0.5f && sent.backend == Wire::kBackendHlxFsr4);
	CHECK(d.worker.ImagesUse() == ImageUse::None && d.f.session.LastUse() == g_now);
	d.Play(65); // the same slot, one round later
	CHECK(Notes::The().Take() == "inputs 65, gate 65 picture, served 65 ok, hlx_pipelining_ready" && d.worker.GateWords()[1] == 65);
}

// However a frame ends, its gate opens, once, and says whether there is a picture.
PICTURE_TEST(WorkerOpensEveryGateOnce) {
	Desk d;
	d.Play(1);
	Notes::The().Take();
	d.Owe(2);
	d.worker.InputsDone(2, false); // never reached
	d.Do();
	CHECK(Notes::The().Take() == "no inputs 2, fallback, gate 2 none" && g_last_line == "{\"event\":\"fallback\",\"invocation\":2,\"why\":\"boundary_not_reached\"}");
	d.Owe(3);
	d.way = Way::Copy;
	d.worker.InputsDone(3, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 3, gate 3 picture");
	d.Owe(4);
	d.way = Way::None; // the player went back to the game's own upscaler
	d.worker.InputsDone(4, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 4, gate 4 none");
	d.Owe(5, [](OwedFrame& o) { o.gated = false; });
	CHECK(d.worker.ImagesUse() == ImageUse::Unknown); // only its inputs are waited for; frame 2 may still come
	d.worker.InputsDone(5, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 5");
	d.way = Way::Upscale;
	d.Owe(6);
	d.f.server->Done(6, -1);
	d.worker.InputsDone(6, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 6, hlx, hlx_failed, gate 6 none, served 6 status");
	CHECK(g_last_line.starts_with("{\"event\":\"hlx_failed\",\"invocation\":6,\"available_mib\":") &&
	      g_last_line.ends_with(",\"why\":\"status\",\"errno\":0,\"status\":-1,\"reply_id\":6,\"waited_ms\":0.0,\"limit_ms\":500}"));
	CHECK(d.f.session.Now().failed == FailedAt::Frame && !d.f.session.Running());
	// The frames let in before that are still served, until the stop: then the server is gone.
	d.Owe(7);
	d.f.server->Done(7);
	d.worker.InputsDone(7, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 7, gate 7 picture, served 7 ok");
}

// No server gets a number that is not one: neither the game's, nor what the settings make of it, nor in a frame it records ahead.
PICTURE_TEST(WorkerSendsNumbersOnly) {
	constexpr float kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();
	Desk            d({.prerecord = true});
	d.sharpness = kNan;
	d.Owe(1, [](OwedFrame& o) { o.numbers.pre_exposure = 3, o.numbers.frame_ms = 20, o.numbers.motion_scale[0] = o.numbers.motion_scale[1] = -8; });
	d.f.server->Note(1);
	d.f.server->Done(1);
	d.worker.InputsDone(1, true);
	d.Do();
	CHECK(d.f.server->Take<Wire::WireFrame>().sharpness == 0 && Notes::The().Count("numbers_replaced") == 1);
	const auto bad = [](OwedFrame& o) {
		o.numbers.jitter[0] = o.numbers.motion_scale[0] = kNan;
		o.numbers.pre_exposure = o.numbers.frame_ms = kInf;
	};
	const auto fine = [](const Wire::WireFrame& f) { return f.jitter[0] == 0 && f.mv_scale[0] == -8 && f.pre_exposure == 3 && f.frame_ms == 20 && f.sharpness == 0; };
	d.Owe(2, bad);
	d.Do();
	const auto ahead = d.f.server->Take<Wire::WireFrame>();
	CHECK(ahead.magic == Wire::kPrepMagic && fine(ahead));
	d.Owe(3, [&](OwedFrame& o) { bad(o), o.pipelining = false; });
	d.f.server->Done(2);
	d.worker.InputsDone(2, true);
	d.f.server->Done(3);
	d.worker.InputsDone(3, true);
	d.Do();
	(void)d.f.server->Take<Wire::WireGo>();
	const auto whole = d.f.server->Take<Wire::WireFrame>();
	CHECK(whole.magic == Wire::kFrameMagic && whole.id == 3 && fine(whole));
	for (uint64_t id = 4; id <= 40; id++) d.Play(id);
	CHECK(Notes::The().Count("numbers_replaced") == 8 && d.f.session.Now().failed == FailedAt::None);
}

// The server had too little memory for a frame: that is what the player reads, unless he has chosen something else by then.
PICTURE_TEST(WorkerServerHasNoRoom) {
	for (const bool other_choice: {false, true}) {
		Desk d;
		d.Owe(1);
		if (other_choice) {
			d.f.session.AskStop();
			d.f.session.NewAttempt();
		}
		d.f.server->Done(1, Wire::kStatusNoRoom);
		d.worker.InputsDone(1, true);
		d.Do();
		const Machine m = d.f.session.Now();
		CHECK(m.phase == Phase::Draining && m.no_room == !other_choice && m.failed == (other_choice ? FailedAt::None : FailedAt::Frame));
		g_now += 2;
		d.Do();
		CHECK(d.f.session.Now().phase == (other_choice ? Phase::Off : Phase::Waiting) && d.f.session.Now().no_room == !other_choice);
	}
}

// The system runs short of memory. The frames that are owed get their pictures while the server answers; then that goes at once, and the images follow when
// nobody reads them any more.
PICTURE_TEST(WorkerGivesWay) {
	Desk d;
	d.Play(1);
	for (const uint64_t id: {2, 3}) d.Owe(id, [](OwedFrame& o) { o.late_reader = true; });
	CHECK(!d.f.session.GiveWay(d.f.session.Now().generation + 1) && d.f.session.Running()); // said of another run
	Notes::The().Take();
	CHECK(d.f.session.GiveWay(d.f.session.Now().generation) && !d.f.session.Running());
	CHECK(!d.f.session.GiveWay(d.f.session.Now().generation)); // once
	for (const uint64_t id: {2, 3}) {
		d.f.server->Done(id);
		d.worker.InputsDone(id, true);
		d.worker.Turn(kNow);
		CHECK(d.f.session.Link() != nullptr);
	}
	CHECK(Notes::The().Take() == "wake, inputs 2, gate 2 picture, served 2 ok, inputs 3, gate 3 picture, served 3 ok");
	d.f.session.NoteUse(); // the first passes of one more were left out before all this, and it comes to its last now
	g_now += 0.2;
	d.Do();
	d.Play(4);
	CHECK(Notes::The().Take() == "inputs 4, gate 4 picture, served 4 ok");
	g_now += 0.24;
	d.Do();
	CHECK(d.f.session.Link() != nullptr);
	g_now += 0.02;
	d.Do();
	CHECK(Notes::The().Take() == "join, hlx_server_gone" && d.f.session.Link() == nullptr && d.f.session.Now().phase == Phase::Draining);
	for (const uint64_t id: {2, 3}) d.worker.ReaderPassed(id, true);
	d.Do();
	CHECK(Notes::The().Take().empty()); // the last use was less than a second ago
	g_now += 2;
	d.Do();
	CHECK(Notes::The().Take() == "unmap 6, images gone, join, hlx_stopped");
	const Machine m = d.f.session.Now();
	CHECK(m.phase == Phase::Waiting && m.failed == FailedAt::Frame && m.no_room);
	CHECK(!d.f.session.Start(Always(Kind::Fsr3), [] { return true; })); // not before there is room again
}

// The server is late already, as one is whose memory the kernel has taken. One frame waits for it, not each that is owed; and all gates are open before it is made to
// end, which can take seconds.
PICTURE_TEST(WorkerGivesWayWithALateServer) {
	Desk d;
	d.Play(1);
	for (uint64_t id = 2; id <= 9; id++) d.Owe(id);
	CHECK(d.f.session.GiveWay(d.f.session.Now().generation));
	Notes::The().Take();
	for (uint64_t id = 2; id <= 9; id++) d.worker.InputsDone(id, true);
	d.Do();
	d.Do();
	const std::string notes = Notes::The().Take();
	CHECK(notes.starts_with("inputs 2, hlx, hlx_failed, gate 2 none, served 2 timeout, inputs 3, hlx, hlx_failed, gate 3 none, served 3 send, inputs 4"));
	CHECK(notes.ends_with("gate 9 none, served 9 send, join, hlx_server_gone"));
	CHECK(d.worker.ImagesUse() == ImageUse::None && d.worker.GateWords()[9] == 9);
}

// The server is late with a frame, and nothing is wrong with the machine: that frame goes without its picture after 0.5 s, those that are owed behind it at once. No
// other is let in until the server has caught up; then it goes on, as the same run.
PICTURE_TEST(WorkerSparesALateServer) {
	Desk d;
	d.Play(1);
	const uint32_t run = d.f.session.Now().generation;
	for (const uint64_t id: {2, 3, 4}) d.Owe(id);
	Notes::The().Take();
	for (const uint64_t id: {2, 3}) d.worker.InputsDone(id, true);
	const auto began = std::chrono::steady_clock::now();
	d.worker.Turn(kNow);
	d.worker.Turn(kNow);
	CHECK(std::chrono::steady_clock::now() - began >= std::chrono::milliseconds(490)); // (that the second is not waited for is what its "behind" says)
	CHECK(Notes::The().Take() == "inputs 2, hlx, hlx_failed, wake, gate 2 none, served 2 timeout, inputs 3, fallback, gate 3 none, served 3 behind");
	CHECK(!d.f.session.Running() && d.f.session.Builds() && d.f.session.Now().failed == FailedAt::None);
	d.f.server->Done(2); // there it is
	d.f.server->Done(4);
	d.worker.InputsDone(4, true); // (and one that was let in before gets its picture)
	d.worker.Turn(kNow);
	CHECK(Notes::The().Take() == "inputs 4, gate 4 picture, served 4 ok");
	d.f.server->TakeAll();
	d.f.server->Done(0);
	d.worker.Turn(kNow);
	CHECK(Soon([&] { return d.f.session.Running(); }) && d.f.server->Take<Wire::WireFrame>().id == 0);
	CHECK(d.f.session.Now().generation == run && Notes::The().Take() == "hlx_trial, network new");
	d.Play(5);
	CHECK(Notes::The().Take().ends_with("inputs 5, gate 5 picture, served 5 ok"));
}

PICTURE_TEST(WorkerStopsWhenNothingIsOwed) {
	Desk d;
	d.Play(1);
	d.Owe(2, [](OwedFrame& o) { o.late_reader = true; });
	CHECK(d.worker.SlotRead(66) && !d.worker.SlotRead(67) && d.worker.Reads(2) && !d.worker.Reads(66));
	d.f.session.AskStop();
	Notes::The().Take();
	g_now += 10;
	d.Do();
	CHECK(d.f.session.Now().phase == Phase::Draining);
	d.f.server->Done(2);
	d.worker.InputsDone(2, true);
	d.Do();
	g_now += 10;
	d.Do();
	CHECK(d.f.session.Now().phase == Phase::Draining && d.worker.ImagesUse() == ImageUse::Read); // its output is
	d.worker.ReaderPassed(66, true); // another's
	d.worker.ReaderPassed(2, false); // given up: it may still be read
	CHECK(d.worker.SlotRead(2) && d.worker.ImagesUse() == ImageUse::Unknown);
	d.worker.ReaderPassed(2, true); // it has got there after all
	CHECK(!d.worker.SlotRead(2) && d.worker.ImagesUse() == ImageUse::None);
	d.Do();
	CHECK(d.f.session.Now().phase == Phase::Off);
	CHECK(Notes::The().Take() == "inputs 2, gate 2 picture, served 2 ok, unmap 6, images gone, join, hlx_stopped");
}

// Marks that never come: the frames that wait for them do not pile up, and each is told that its inputs were not reached.
PICTURE_TEST(WorkerOwesAsManyFramesAsThereAreSlots) {
	Desk           d;
	const uint32_t most = Picture::Gpu::kSlots;
	for (uint64_t id = 1; id <= most; id++) d.Owe(id, [](OwedFrame& o) { o.gated = false; });
	d.Do();
	CHECK(d.worker.Find(1) != nullptr && Notes::The().Take().empty());
	for (uint64_t id = most + 1; id <= most + 3; id++) {
		d.Owe(id, [](OwedFrame& o) { o.gated = false; });
		d.Do();
	}
	CHECK(Notes::The().Take() == "no inputs 1, no inputs 2, no inputs 3");
	CHECK(d.worker.Find(3) == nullptr && d.worker.Find(4) != nullptr && d.worker.Find(most + 3) != nullptr);
	d.worker.InputsDone(1, true); // (its mark comes after all: nobody waits for it)
	d.Do();
	CHECK(Notes::The().Take().empty());
}

// The worker may be busy with another frame while more come than there are slots: each one too many gives up a frame of its own, once.
PICTURE_TEST(WorkerOwesNoMoreBehindABusyWorker) {
	const uint64_t most = Picture::Gpu::kSlots;
	for (const uint64_t between_turns: {2, 5, 300}) {
		Desk       d;
		uint64_t   id   = 0;
		const auto owed = [&] {
			uint64_t n = 0;
			for (uint64_t i = 1; i <= id; i++) n += d.worker.Find(i) != nullptr ? 1 : 0;
			return n;
		};
		while (id < 600) {
			for (uint64_t i = 0; i < between_turns; i++) d.Owe(++id, [](OwedFrame& o) { o.gated = false; });
			for (uint64_t i = 0; i < between_turns; i++) d.Do();
			CHECK(owed() == std::min(id, most) && d.worker.Find(id) != nullptr && (id <= most || d.worker.Find(id - most) == nullptr));
		}
		std::string each; // in their order, none twice
		for (uint64_t i = 1; i <= id - most; i++) each += (i == 1 ? "no inputs " : ", no inputs ") + std::to_string(i);
		CHECK(Notes::The().Take() == each);
	}
}

PICTURE_TEST(WorkerGivesNobodyUpForOneGivenUp) {
	const uint64_t most = Picture::Gpu::kSlots;
	Desk           d;
	const auto     owe = [&](uint64_t id) { d.Owe(id, [](OwedFrame& o) { o.gated = false; }); };
	for (uint64_t id = 1; id <= most; id++) owe(id);
	d.worker.InputsDone(2, true);
	owe(most + 1);         // for which 1 is given up
	d.worker.Turn(kNow);   // 2 is done: with 1, which the worker has yet to let go, the list is as long as there are slots
	owe(most + 2);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 2, no inputs 1" && d.worker.Find(3) != nullptr);
}

// A reader whose end is not known holds its slot, and the images, only until the ring has passed a later one.
PICTURE_TEST(WorkerReadersGivenUpComeBack) {
	Desk d;
	d.Play(1);
	for (const uint64_t id: {2, 3, 4}) d.Owe(id, [](OwedFrame& o) { o.late_reader = true; });
	for (const uint64_t id: {2, 3, 4}) {
		d.f.server->Done(id);
		d.worker.InputsDone(id, true);
		d.Do();
	}
	d.worker.ReaderPassed(3, false);
	d.worker.ReaderPassed(1, true);
	CHECK(d.worker.SlotRead(2) && d.worker.SlotRead(3) && d.worker.SlotRead(4));
	d.worker.ReaderPassed(5, true); // (one that is not the worker's own: a packet scaled plainly)
	CHECK(d.worker.SlotRead(2) && !d.worker.SlotRead(3) && d.worker.SlotRead(4)); // the others are waited for: their own marks come
	d.worker.ReaderPassed(2, true);
	d.worker.ReaderPassed(4, true);
	CHECK(d.worker.ImagesUse() == ImageUse::None);
}

// A stop comes to its end whatever becomes of the marks it waits for. Work whose end is not known may still get to the images: they stay.
PICTURE_TEST(WorkerStopsWithoutTheEndMarks) {
	struct Case {
		const char* what;
		bool        gated_only, given_up; // given_up: by the tracker of the marks; else nothing is heard of them
	};
	for (const Case& c: {Case {"the frame's inputs", true, true}, Case {"the frame's inputs, no word", true, false}, Case {"its reader", false, true},
	                     Case {"its reader, no word", false, false}}) {
		Desk d;
		d.Play(1);
		d.Owe(2, [&](OwedFrame& o) { o.late_reader = !c.gated_only; });
		if (!c.gated_only) {
			d.f.server->Done(2);
			d.worker.InputsDone(2, true);
			d.Do();
		}
		d.f.session.AskStop();
		d.Do();
		Notes::The().Take();
		if (c.given_up) {
			if (c.gated_only) d.worker.InputsDone(2, false);
			if (!c.gated_only) d.worker.ReaderPassed(2, false);
			g_now += 2;
		} else {
			g_now += 29.9;
			d.Do();
			CHECK(d.f.session.Now().phase == Phase::Draining && Notes::The().Take().empty());
			g_now += 0.2;
		}
		d.Do();
		g_now += 1.1; // (an opened gate counts as a use)
		d.Do();
		const std::string stopped = "memory_kept, images gone, join, hlx_stopped";
		const std::string before  = c.gated_only ? "no inputs 2, fallback, gate 2 none, " : c.given_up ? "" : "hlx_reader_given_up, ";
		CHECK(d.f.session.Now().phase == Phase::Off && Notes::The().Take() == before + stopped);
		CHECK(d.worker.SlotRead(2) == !c.gated_only); // (tables of the slot may still be read as well)

		// The next run is one like any other, also when the tracker's word comes only now.
		CHECK(d.f.Start());
		if (!c.given_up && c.gated_only) d.worker.InputsDone(2, false);
		if (!c.given_up && !c.gated_only) d.worker.ReaderPassed(2, false);
		d.Play(3);
		d.f.session.AskStop();
		Notes::The().Take();
		g_now += 2;
		d.Do();
		CHECK(d.f.session.Now().phase == Phase::Off && Notes::The().Take() == "unmap 6, images gone, join, hlx_stopped");
	}
}

// The tracker of the marks looks for 12 s, then waits 12 s for the ring: its word, which knows more, comes before a stop gives anything up.
PICTURE_TEST(WorkerLeavesTheTrackerItsTime) {
	Desk d;
	d.Play(1);
	d.Owe(2, [](OwedFrame& o) { o.late_reader = true; });
	d.Owe(3);
	d.f.session.AskStop();
	d.Do();
	Notes::The().Take();
	g_now += 24.5;
	d.Do();
	CHECK(Notes::The().Take().empty());
	d.f.server->Done(2);
	d.f.server->Done(3);
	d.worker.InputsDone(2, true); // a mark was lost, the ring is done
	d.worker.InputsDone(3, true);
	d.worker.ReaderPassed(2, true);
	d.Do();
	g_now += 2;
	d.Do();
	CHECK(Notes::The().Take() == "inputs 2, gate 2 picture, served 2 ok, inputs 3, gate 3 picture, served 3 ok, unmap 6, images gone, join, hlx_stopped");
}

// Only what stands still is given up: gates that open while a stop waits show that the marks come.
PICTURE_TEST(WorkerWaitsWhileGatesOpen) {
	Desk d;
	d.Play(1);
	for (uint64_t id = 2; id <= 5; id++) d.Owe(id);
	g_now += 100; // (before the stop: that does not count)
	d.f.session.AskStop();
	d.Do();
	for (uint64_t id = 2; id <= 4; id++) {
		g_now += 15;
		d.f.server->Done(id);
		d.worker.InputsDone(id, true);
		d.Do();
	}
	CHECK(d.worker.ImagesUse() == ImageUse::Frames && d.worker.Find(5) != nullptr);
}

// Frames that only have frame generation's guides keep coming while a stop waits: there is no quiet moment, and the stop needs none.
PICTURE_TEST(WorkerStopsWhileFramesCome) {
	Desk d;
	d.Play(1);
	d.f.session.AskStop();
	g_now += 2;
	for (const uint64_t id: {2u, 3u}) {
		d.Owe(id, [](OwedFrame& o) { o.gated = false; });
		d.worker.InputsDone(id, true);
	}
	d.worker.Turn(kNow);
	CHECK(d.f.session.Now().phase == Phase::Off && d.worker.Find(3) != nullptr);
}

// The server records the next frame while the GPU is still at it.
PICTURE_TEST(WorkerPrerecords) {
	Desk d({.prerecord = true});
	d.Owe(1);
	d.Do();
	CHECK(d.f.server->Nothing()); // not before it said that it can
	d.f.server->Note(1);
	d.f.server->Done(1);
	d.worker.InputsDone(1, true);
	d.Do();
	CHECK(g_last_line.starts_with("{\"event\":\"hlx\"") && Notes::The().Count("hlx_pipelining_ready") == 1);
	(void)d.f.server->Take<Wire::WireFrame>();

	d.sharpness = 0.25f;
	d.Owe(2);
	d.Owe(3); // behind it: its job would go ahead of frame 2's
	d.Owe(4, [](OwedFrame& o) { o.gated = false; });
	d.Do();
	const auto recorded = d.f.server->Take<Wire::WireFrame>();
	CHECK(recorded.magic == Wire::kPrepMagic && recorded.id == 2 && recorded.sharpness == 0.25f && d.f.server->Nothing());
	d.f.server->Done(2);
	d.worker.InputsDone(2, true);
	d.Do();
	CHECK(d.f.server->Take<Wire::WireGo>().id == 2);
	d.f.server->Done(3);
	d.worker.InputsDone(3, true);
	d.Do();
	CHECK(d.f.server->Take<Wire::WireFrame>().magic == Wire::kFrameMagic);

	d.Owe(5, [](OwedFrame& o) { o.pipelining = false; });
	d.Do();
	CHECK(d.f.server->Nothing());
	d.worker.InputsDone(5, false);
	d.Owe(6);
	d.Do();
	(void)d.f.server->Take<Wire::WireFrame>();
	d.worker.InputsDone(6, false); // recorded, and then never reached
	d.Do();
	CHECK(d.f.server->Take<Wire::WireGo>().cancel == 1);

	d.Owe(7, [](OwedFrame& o) { o.pipelining = false; });
	d.Owe(8); // an older one is still owed, though not recorded
	d.Do();
	CHECK(d.f.server->Nothing());
}

// Nothing is recorded or started ahead for a server that has failed, or for a player who has gone back to the game's own upscaler.
// The translator throws a frame's commands away: nothing of it is owed, a stop does not wait for it, and the same frame can come again under its number.
PICTURE_TEST(WorkerWithdraws) {
	Desk d({.prerecord = true});
	d.Play(1); // (with a note: this server takes frames ahead)
	Notes::The().Take();
	d.Owe(2, [](OwedFrame& o) { o.numbers.render = {1280, 720}; });
	d.Do(); // the server has recorded its job
	const auto first = d.f.server->Take<Wire::WireFrame>();
	CHECK(first.magic == Wire::kPrepMagic && first.id == 2 && first.rw == 1280);
	CHECK(d.worker.Withdraw(2) != nullptr && d.worker.Find(2) == nullptr && d.worker.ImagesUse() == ImageUse::None && d.worker.Withdraw(2) == nullptr);
	d.Owe(2, [](OwedFrame& o) { o.numbers.render = {1920, 1080}; }); // (before the worker has got to the first one's end)
	d.Do();
	CHECK(Notes::The().Take() == "withdrawn 2" && d.worker.GateWords()[2] != 2);
	CHECK(d.f.server->Take<Wire::WireGo>().cancel == 1); // the first one's job goes, and the server records the second one's
	const auto second = d.f.server->Take<Wire::WireFrame>();
	CHECK(second.magic == Wire::kPrepMagic && second.id == 2 && second.rw == 1920);
	d.f.server->Done(2);
	d.worker.InputsDone(2, true);
	d.Do();
	const auto go = d.f.server->Take<Wire::WireGo>();
	CHECK(go.id == 2 && go.cancel == 0 && Notes::The().Take().find("gate 2 picture") != std::string::npos);

	d.Owe(3, [](OwedFrame& o) { o.late_reader = true; }); // a packet's: its slot
	CHECK(d.worker.SlotRead(3) && d.worker.Withdraw(3) != nullptr && !d.worker.SlotRead(3) && d.worker.ImagesUse() == ImageUse::None);
	d.Owe(4, [](OwedFrame& o) { o.gated = false; }); // copies of guides alone
	d.Do();
	Notes::The().Take();
	CHECK(d.worker.Withdraw(4) != nullptr);
	d.Do();
	CHECK(Notes::The().Take().empty());
}

PICTURE_TEST(WorkerDoesNothingAheadInVain) {
	{
		Desk d({.prerecord = true});
		d.Play(1);
		d.Owe(2);
		d.f.server->Done(2, -1);
		d.worker.InputsDone(2, true);
		d.Do();
		CHECK(d.f.session.Now().failed == FailedAt::Frame);
		d.f.server->TakeAll();
		d.Owe(3); // (let in before the failure was known)
		d.Do();
		CHECK(d.f.server->Nothing());
	}
	{
		Desk d({.prerecord = true});
		d.Play(1);
		d.way = Way::None;
		d.Owe(2);
		d.Do();
		CHECK(d.f.server->Nothing());
	}
	{
		Desk       d(kAll);
		const Pipe commands;
		d.Play(1);
		d.Owe(2);
		d.Do();
		CHECK(d.f.server->Take<Wire::WireFrame>().magic == Wire::kPrepMagic);
		d.way = Way::None;
		d.worker.Submitted(2, Picture::OwnedFd(dup(commands.ends[0])));
		d.Do();
		CHECK(d.f.server->Nothing());
	}
}

// The work behind the gate is with the kernel before the server is done: the ring waits for the image's own fence.
PICTURE_TEST(WorkerReleasesEarly) {
	Desk       d(kAll);
	const Pipe job, commands;
	d.fence = job.ends[0];
	d.Owe(1);
	d.f.server->Note(1, 2);
	d.f.server->Done(1);
	d.worker.InputsDone(1, true);
	d.Do();
	CHECK(Notes::The().Take() == "hlx_pipelining_ready, inputs 1, ring waits, gate 1 picture, hlx_early_release, hlx_first_frame, hlx, served 1 ok");
	(void)d.f.server->Take<Wire::WireFrame>();

	// At the start of its job already, when the game's commands are submitted.
	d.Owe(2);
	d.Do();
	(void)d.f.server->Take<Wire::WireFrame>();
	d.f.server->Note(2, 2);
	d.worker.Submitted(2, Picture::OwnedFd(dup(commands.ends[0])));
	d.Do();
	OwnedFd fence;
	CHECK(d.f.server->Take<Wire::WireGo>(&fence).magic == Wire::kGoFenceMagic && fence);
	CHECK(Notes::The().Take() == "ring waits, gate 2 picture, hlx_early_release, hlx_early_start");
	CHECK(d.worker.ImagesUse() == ImageUse::Frames); // the server still works on it
	d.f.server->Done(2, -1); // and fails: nothing to be done about it, the gate is open
	d.worker.InputsDone(2, true);
	d.Do();
	CHECK(Notes::The().Take() == "inputs 2, hlx, hlx_failed, hlx_early_release_failed_frame, served 2 status" && d.Picture(2));
}

// The gate of a frame released early stands open, and the GPU may be looking at its flags: whatever becomes of the frame after that changes neither.
PICTURE_TEST(WorkerOpensAnEarlyGateOnce) {
	struct Case {
		const char* then;
		Way         way;
		bool        reached;
		const char* says;
	};
	for (const Case& c: {Case {"the player goes back to the game's own upscaler", Way::None, true, "inputs 2"},
	                     Case {"a diagnostic mode", Way::Copy, true, "inputs 2"},
	                     Case {"its commands are given up", Way::Upscale, false, "no inputs 2, fallback"}}) {
		Desk       d(kAll);
		const Pipe job, commands;
		d.fence = job.ends[0];
		d.Play(1);
		d.Owe(2);
		d.Do();
		d.f.server->Note(2, 2);
		d.worker.Submitted(2, Picture::OwnedFd(dup(commands.ends[0])));
		d.Do();
		CHECK(Notes::The().Count("gate 2 picture") == 1);
		Notes::The().Take();
		d.way = c.way;
		d.worker.InputsDone(2, c.reached);
		d.Do();
		CHECK(Notes::The().Take() == c.says && d.Picture(2) && d.worker.GateWords()[2] == 2);
	}
}

PICTURE_TEST(WorkerEarlyReleaseNotPossible) {
	const Pipe job, signalled;
	signalled.Signal();
	const auto first = [](Desk& d) {
		d.Owe(1, [](OwedFrame&) {});
		d.f.server->Note(1);
		d.f.server->Done(1);
		d.worker.InputsDone(1, true);
		d.Do();
	};
	{
		Desk d({.early_release = true});
		first(d); // the kernel does not say what is to be waited for
		CHECK(Notes::The().Take() == "hlx_pipelining_ready, inputs 1, hlx_early_release_off, hlx_first_frame, hlx, gate 1 picture, served 1 ok");
		d.fence = job.ends[0];
		d.Play(2); // off for good
		CHECK(Notes::The().Take() == "inputs 2, gate 2 picture, served 2 ok");
	}
	{
		Desk d({.early_release = true});
		d.fence      = job.ends[0];
		d.ring_waits = false;
		first(d);
		CHECK(Notes::The().Take() == "hlx_pipelining_ready, inputs 1, ring waits, hlx_early_release_off, hlx_first_frame, hlx, gate 1 picture, served 1 ok");
	}
	{
		Desk d({.early_release = true});
		d.fence = job.ends[0];
		for (const uint64_t id: {1u, 2u}) { // on a compute ring there is no such wait; said once
			d.Owe(id, [](OwedFrame& o) { o.compute_ring = true; });
			d.f.server->Note(id);
			d.f.server->Done(id);
			d.worker.InputsDone(id, true);
		}
		d.Do();
		CHECK(Notes::The().Count("hlx_early_release_skipped") == 1 && Notes::The().Count("ring waits") == 0 && Notes::The().Count("gate 2 picture") == 1);
	}
	{
		Desk d({.early_release = true});
		d.fence = signalled.ends[0]; // the job is not on the image: after eight of them it is given up
		for (uint64_t id = 1; id <= 7; id++) d.Play(id);
		CHECK(Notes::The().Count("hlx_early_release_off") == 0);
		d.Play(8);
		CHECK(Notes::The().Count("hlx_early_release_off") == 1 && Notes::The().Count("ring waits") == 0);
	}
	static_assert(!EarlyReleaseHopeless(7, 7) && EarlyReleaseHopeless(8, 31) && !EarlyReleaseHopeless(8, 32));
}

PICTURE_TEST(WorkerRoundTripLines) {
	Desk d;
	for (uint64_t id = 1; id <= 300; id++) d.Play(id);
	CHECK(Notes::The().Count("hlx") == 1); // the first frame's
	d.Play(301);
	CHECK(Notes::The().Count("hlx") == 2 && g_last_line.find("\"invocation\":301,\"ok\":1,\"frames\":300,\"failures\":0,") != std::string::npos);
}
