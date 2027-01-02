// Frame generation in the presenter, driven by a scripted display: a fixed refresh rate or VRR, games of several rates, stalls, changes of the
// player's mind, grants that end. The cases that once went wrong are named below. How even the pictures are: PresenterPaceTests.cpp.
#include "graphics/picture/control/makoVariant.h"
#include "presenterWorld.h"

namespace MakoVariant = Picture::Control::MakoVariant;

namespace {
constexpr PaceSettings kUnpaced {.mode = PaceMode::Off};
void PlayVrr(Side& side, const std::function<double(int)>& interval, int frames, double display_hz = 120) { // (no cap but the display's)
	Game game {.interval = interval, .frames = frames, .rate = -1};
	PlayVrr(side, game, 60, static_cast<uint32_t>(display_hz));
}
void PlayFixed(Side& side, double interval, int frames, uint32_t hz) {
	Game game {.interval = [interval](int) { return interval; }, .frames = frames};
	PlayFixed(side, game, {.vblank_hz = hz, .display_hz = hz});
}
// ---- Whatever happens: every frame of the game is shown once, in order, or was given up; nothing is lost, kept or freed twice ----
// `latency`: of each submission, in seconds; below 0: any, up to a few milliseconds.
void AnyDisplay(int seed, double latency = -1) {
	Begin("AnyDisplay", seed, kChoices[static_cast<size_t>(seed) % std::size(kChoices)]);
	g.latency = latency;
	Side         side({.mode = seed % 7 == 0 ? PaceMode::Off : PaceMode::Midway});
	bool         vrr       = g.Chance(50);
	const int    refreshes = 1 + seed % 3 % 2; // of the display, a vblank
	const double refresh  = 1.0 / std::array {60, 90, 120}[g.random() % 3];
	const double interval = 1.0 / std::array {60, 47, 30, 29, 24, 12}[g.random() % 6];
	const int    rare     = std::array {0, 1, 4}[g.random() % 3]; // percent
	g.refuse              = std::array {0, 5, 100}[g.random() % 3];
	std::deque<Frame*> flips;
	double             next_vblank = g.now + refresh, next_frame = g.now;
	const auto         flip = [&] {
		if (flips.empty()) return;
		side.Flip(*flips.front());
		flips.pop_front();
	};
	for (int step = 0; step < 1500; step++) {
		if (g.Chance(rare)) g.Allow(kChoices[g.random() % std::size(kChoices)]);
		if (g.Chance(rare)) g.now += 0.3; // a stall
		if (g.Chance(rare)) g.ready = !g.ready;
		if (g.Chance(rare)) side.Clear();
		if (g.Chance(rare)) vrr = !vrr; // the display begins to follow the pictures, or stops
		for (; g.now >= next_frame; next_frame = std::max(next_frame + interval, g.now - interval)) {
			if (flips.size() < 2) flips.push_back(&side.NewFrame());
		}
		if (vrr) {
			const double in = side.framegen.PendingIn(1.0 / 120);
			if (in <= 0) {
				(void)side.framegen.ShowPending();
				continue;
			}
			if (g.now >= next_vblank || (!flips.empty() && !side.framegen.Dynamic())) {
				next_vblank = g.now + refresh;
				flip();
				(void)side.framegen.Vblank();
			}
			g.now += std::min({in, std::max(next_vblank - g.now, 1e-4), std::max(next_frame - g.now, 1e-4)});
		} else {
			g.now       = std::max(g.now, next_vblank);
			next_vblank = std::max(next_vblank + refresh, g.now);
			if (!side.framegen.Tick({.refreshes = static_cast<double>(refreshes)})) {
				const bool flips_now = !flips.empty();
				flip();
				if (!side.framegen.Vblank() && !flips_now) (void)side.framegen.ShowPending();
			}
			while (g.now < next_vblank) { // pictures between two ticks (WaitForFixedVblank)
				g.now += std::max(std::min(side.framegen.SlotIn(), next_vblank - g.now), 0.0001);
				(void)side.framegen.ShowPending();
			}
		}
	}
	CHECK(g.frames.size() <= 10); // (four that wait or are queued at the dynamic cadence, two flips, the one on screen, what is being made)
	CHECK(g.back == 0); // no picture shows an older moment of the game than the one before
	CHECK(!g.shown.empty() && std::is_sorted(g.shown.begin(), g.shown.end()));
	const bool in_time = g.grant.choice.maker != Maker::Helix || latency < 0.02; // (its picture is asked for only when the frame's copy is done: it can be too late for its turn every time)
	if (rare == 0 && g.refuse == 0 && g.grant.choice.maker != Maker::None && interval > 1.5 * refresh && in_time) CHECK(g.shown_generated > 0);
	// The end: off, and one more frame.
	g.Allow({});
	for (Frame* f: flips) Pool().Release(f);
	side.Flip(side.NewFrame());
	for (int i = 0; i < 12 && !vrr; i++) { // (behind those that still wait for their refresh)
		g.now += refresh;
		if (!side.framegen.Tick({.refreshes = static_cast<double>(refreshes)})) (void)side.framegen.ShowPending();
	}
	for (int i = 0; i < 12 && vrr; i++) {
		if (side.framegen.PendingIn(1.0 / 120) <= 0) (void)side.framegen.ShowPending();
		g.now += refresh;
	}
	CHECK(g.generators == 0 && !g.held && !side.framegen.HoldsReal());
	side.Clear();
	CHECK(g.free.size() == g.frames.size());
}

// ---- A loaded GPU: pictures at the dynamic cadence wait for several vblanks. One of the game's frames waits, a generated picture behind it, and the
// generator stops making them (its program is not ready, the memory for one is gone): the same frame would be due once more. Then all is given back. ----
void FrameThatIsDueAgain() {
	int again = 0;
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (int stop = 420; stop < 440; stop++) {
			for (const int more: {1, 2, 3, 4, 5, 6}) {
				Begin("FrameThatIsDueAgain", stop, {maker, true});
				g.latency = 0.09;
				Side side;
				for (int vblank = 0; vblank < stop + more; vblank++) { // on 60 vblanks 60 frames a second less one now and then, so that a picture is seen done, then 12
					g.now += 1.0 / 60;
					if (vblank >= stop) maker == Maker::Mako ? void(g.ready = false) : void(g.no_output = true);
					while (side.framegen.PendingIn(1.0 / 60) <= 0) (void)side.framegen.ShowPending();
					if (vblank < 360 ? vblank % 12 != 0 : vblank % 5 == 0) side.Flip(side.NewFrame());
					const uint64_t shown = g.pictures;
					(void)side.framegen.Vblank();
					again += vblank >= stop && g.pictures == shown ? 1 : 0;
				}
				side.Clear(); // (a frame that is given back twice ends the emulator: FramePool::Release)
				CHECK(g.free.size() == g.frames.size());
			}
		}
	}
	CHECK(again > 0);
}

// ---- A loaded GPU at the dynamic cadence, with a picture every vblank: each takes longer than one, and they are held back until they are done ----
void HeldBackUntilDone() {
	for (const bool vrr: {true, false}) {
		for (int step = 0; step < 16; step++) { // (where between two vblanks the game's frames come: with some every single picture is a generated one)
			Begin("HeldBackUntilDone", step, {Maker::Fsr3, true});
			g.latency = vrr ? 0.025 : 0.04;
			Side side;
			Game game {.interval = [step](int i) { return i == 0 ? 0.001 * step : 1 / 30.0; }, .frames = 120};
			vrr ? PlayVrr(side, game, 60, 60) : PlayFixed(side, game, {.vblank_hz = 60, .display_hz = 60});
			side.Clear();
			int all = 0, done = 0;
			for (const World::Handed& h: g.handed) {
				if (!h.generated || h.at < g.handed.front().at + 2) continue;
				all++;
				done += h.ready < h.at + (vrr ? 0.0006 : 0.0125) ? 1 : 0; // (at a fixed rate: by the next vblank of the display, 12.5 ms later)
			}
			if (std::getenv("TABLE") != nullptr) std::printf("held back, %s %2d: %d of %d done\n", vrr ? "VRR" : "fixed", step, done, all);
			CHECK(all > 50 && done > 0.95 * all);
		}
	}
}

// ---- VRR comes on while pictures wait for refreshes, and a flip is there at once: they are older than its own ----
void VrrComesOnWhileSomeWait() {
	int waited = 0;
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const double fps: {31.0, 26.0, 40.0, 47.0}) {
			for (int step = 0; step < 24; step++) {
				Begin("VrrComesOnWhileSomeWait", step, {maker});
				g.latency = 0.005 + 0.001 * step;
				Side side;
				Game game {.interval = [fps](int) { return 1 / fps; }, .frames = 40 + step};
				PlayFixed(side, game, {.vblank_hz = 60, .display_hz = 120});
				waited += side.framegen.HoldsReal() ? 1 : 0;
				(void)side.framegen.PendingIn(1.0 / 120);
				for (int i = 0; i < 4; i++) {
					side.Flip(side.NewFrame());
					while (side.framegen.PendingIn(1.0 / 120) <= 0) (void)side.framegen.ShowPending();
					g.now += 0.012;
					while (side.framegen.PendingIn(1.0 / 120) <= 0) (void)side.framegen.ShowPending();
				}
				CHECK(g.back == 0);
				side.Clear();
				CHECK(g.free.size() == g.frames.size());
			}
		}
	}
	CHECK(waited > 20);
}

// ---- A real frame that is given up takes its time with it ----
void GivenUpFrameTakesItsTime() {
	Begin("GivenUpFrameTakesItsTime", 0, {Maker::Mako});
	Side side({.lead = false});
	(void)side.framegen.PendingIn(0); // (VRR)
	g.latency = 0.006;
	for (int i = 0; i < 6; i++) {
		g.now += 0.01;
		(void)side.framegen.PendingIn(0);
		g.now += 0.02;
		side.Flip(side.NewFrame());
	}
	CHECK(side.framegen.HoldsReal() && side.framegen.PendingIn(0) < 1); // paced
	side.Clear();
	CHECK(!side.framegen.HoldsReal());
	CHECK(std::isinf(side.framegen.PendingIn(0)));
	g.Allow({Maker::Fsr3}); // the next one is another generator's, and has a time of its own, once its picture is done
	g.now += 0.4;           // after a pause nothing is made between, and the game may not flip again for long: the frame goes out at once
	side.Flip(side.NewFrame());
	CHECK(side.framegen.HoldsReal() && side.framegen.PendingIn(1.0 / 120) < 0.0001);
	g.now += 0.0001;
	CHECK(side.framegen.PendingIn(1.0 / 120) <= 0 && side.framegen.ShowPending() && !side.framegen.HoldsReal());
	for (int i = 0; i < 30; i++) {
		g.now += 0.01;
		(void)side.framegen.PendingIn(0);
		g.now += 0.02;
		side.Flip(side.NewFrame());
	}
	CHECK(side.framegen.PendingIn(0) == 0.0005);
	g.now += 0.007;
	CHECK(std::abs(side.framegen.PendingIn(0) - 0.015) < 0.002);
	side.Clear();
}

// How long the pictures of one kind stood on the screen, the first `skip` pictures left out.
struct Stood {
	double least = kNever, most = 0, sum = 0;
	int    n     = 0;
	void   Add(double s) {
		least = std::min(least, s);
		most  = std::max(most, s);
		sum += s;
		n++;
	}
	[[nodiscard]] double Mean() const { return sum / n; }
};
struct Seen { // (SEEN=1 in the environment prints them)
	Stood  real, generated, lead; // lead: from a real frame's hand-over to the next generated one's
	double rate = 0;              // real frames a second
	double off  = 0;              // the mean of how far a picture's time is from the mean, for both kinds
	int    ahead = 0;
};
Seen Look(size_t skip = 80) {
	Seen  s;
	const auto& h = g.handed;
	CHECK(h.size() > skip + 100);
	Stood all;
	for (size_t i = skip; i + 1 < h.size(); i++) {
		CHECK(h[i].generated != h[i + 1].generated); // in turn
		const double stood = h[i + 1].shown - h[i].shown;
		(h[i].generated ? s.generated : s.real).Add(stood);
		if (!h[i].generated) s.lead.Add(h[i + 1].at - h[i].at);
		s.ahead += h[i].ahead ? 1 : 0;
		all.Add(stood);
	}
	for (size_t i = skip; i + 1 < h.size(); i++) s.off += std::abs(h[i + 1].shown - h[i].shown - all.Mean()) / all.n;
	s.rate = 1 / (2 * all.Mean());
	return s;
}
Seen SeenOnVrr(const char* name, Maker maker, const PaceSettings& pace, const std::function<double(int)>& interval, double latency = 0.005, double hz = 120) {
	Begin(name, 0, {maker});
	g.latency = latency;
	Side side(pace);
	PlayVrr(side, interval, 600, hz);
	const Seen s = Look();
	if (std::getenv("SEEN") != nullptr) {
		std::printf("%-22s %s pace %d: game %5.1f fps; generated %5.2f (%5.2f-%5.2f), real %5.2f (%5.2f-%5.2f) ms, off %.2f; real before next %.2f; ahead %d\n", name,
		            maker == Maker::Mako ? "mako" : "fsr3", static_cast<int>(pace.mode), s.rate, s.generated.Mean() * 1e3, s.generated.least * 1e3,
		            s.generated.most * 1e3, s.real.Mean() * 1e3, s.real.least * 1e3, s.real.most * 1e3, s.off * 1e3, s.lead.Mean() * 1e3, s.ahead);
	}
	side.Clear();
	return s;
}

// ---- With VRR the real frame stands as long as the generated one, whoever made that; not paced, it goes out right before the next one (I59) ----
void RealFrameMidwayWithVrr() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const double fps: {24.0, 30.0, 40.0, 50.0}) {
			for (const double latency: {0.002, 0.005, 0.009}) {
				const auto   interval = [fps](int) { return 1 / fps; };
				const Seen   s        = SeenOnVrr("RealFrameMidwayWithVrr", maker, {}, interval, latency);
				const double half     = 0.5 / fps;
				CHECK(std::abs(s.rate - fps) < 0.02 * fps);
				CHECK(s.real.least > half - 0.0012 && s.real.most < half + 0.0012 && s.generated.least > half - 0.0012 && s.generated.most < half + 0.0012);
				CHECK(s.ahead > 500); // all of them
				const Seen old = SeenOnVrr("RealFrameMidwayWithVrr", maker, kUnpaced, interval, latency);
				CHECK(old.ahead == 0 && old.lead.most < 0.002 && old.off > 2 * s.off);
			}
		}
	}
}

// ---- The real frame stays behind the generated one for the shortest refresh of whichever display it is, and no longer when that is the limit ----
void ShortestRefreshOfAnyDisplay() {
	for (const double hz: {60.0, 90.0, 120.0, 144.0}) {
		for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
			for (const double share: {0.5, 0.4}) { // the game at half the display's rate, and slower
				const Seen s = SeenOnVrr("ShortestRefreshOfAnyDisplay", maker, {}, [&](int) { return 1 / (share * hz); }, 0.004, hz);
				CHECK(std::abs(s.rate - share * hz) < 0.02 * hz && s.generated.least > 1 / hz - 1e-6 && s.real.least > 1 / hz - 1e-6);
				CHECK(s.generated.most < 0.5 / (share * hz) + 0.0012 && s.real.most < 0.5 / (share * hz) + 0.0012);
			}
			Begin("ShortestRefreshOfAnyDisplay", 0, {maker}); // a game a little too fast for it: the wait is that refresh, and 0.1 ms
			g.latency = 0.001;
			Side side({.lead = false});
			(void)side.framegen.PendingIn(1 / hz);
			double in = 0;
			for (int i = 0; i < 4; i++) {
				side.Flip(side.NewFrame());
				g.now += 0.002;
				in = side.framegen.PendingIn(1 / hz);
				CHECK(std::abs(in - (1 / hz + 0.0001)) < 1e-9);
				g.now += in;
				CHECK(side.framegen.PendingIn(1 / hz) <= 0 && side.framegen.ShowPending());
				g.now += 1.92 / hz - 0.002 - in;
			}
			side.Clear();
		}
	}
}

// ---- The main layer gets the waiting real frame from the caller (SetMainLayer): it is his then, and any other waiting one goes back ----
void LeavesTheFrameToTheCaller() {
	for (const bool dynamic: {false, true}) {
		for (const bool same: {false, true}) {
			Begin("LeavesTheFrameToTheCaller", 0, {Maker::Fsr3, dynamic});
			Side side;
			for (int i = 0; i < 4; i++) {
				g.now += 1.0 / 30;
				side.Flip(side.NewFrame());
			}
			Frame* mine = &side.NewFrame();
			if (same) {
				g.now += 1.0 / 30;
				side.Flip(*mine);
			}
			CHECK(side.framegen.HoldsReal());
			side.framegen.Leave(mine);
			CHECK(!side.framegen.HoldsReal() && mine->busy);
			if (g.layers[0].frame != nullptr && g.layers[0].frame != mine) Pool().Release(g.layers[0].frame); // (as SetMainLayer)
			g.layers[0] = {mine, 0, false};
			side.Clear();
			CHECK(g.free.size() == g.frames.size()); // every frame went back, once
		}
	}
}

// ---- Each of the pacing's settings does what it says ----
void EachPaceSettingHolds() {
	const auto   interval = [](int) { return 1.0 / 30; };
	const double half     = 0.5 / 30;
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		const Seen drawn_then = SeenOnVrr("EachPaceSettingHolds", maker, {.draw_ahead = false}, interval);
		CHECK(drawn_then.ahead == 0 && std::abs(drawn_then.real.Mean() - half) < 0.001);
		// What drawing and handing over take is made up for by the lead: half a millisecond of it here.
		const Seen without = SeenOnVrr("EachPaceSettingHolds", maker, {.lead = false, .draw_ahead = false}, interval);
		CHECK(without.generated.Mean() > drawn_then.generated.Mean() + 0.0004 && without.generated.Mean() < drawn_then.generated.Mean() + 0.0008);
	}
	// Generated pictures that take 4 ms and 8 ms in turn: half an interval after each, or the middle between them.
	const auto swings = [&](PaceMode mode) {
		Begin("EachPaceSettingHolds", 0, {Maker::Fsr3});
		g.latency = 0.004;
		g.swing   = 0.004;
		Side side({.mode = mode});
		PlayVrr(side, interval, 400);
		side.Clear();
		return Look();
	};
	const Seen halfway = swings(PaceMode::Halfway), midway = swings(PaceMode::Midway);
	CHECK(halfway.generated.most - halfway.generated.least < 0.001 && halfway.real.most - halfway.real.least > 0.007);
	CHECK(std::abs(midway.generated.most - midway.generated.least - 0.002) < 0.0005 && std::abs(midway.real.most - midway.real.least - 0.006) < 0.0005); // (what cannot be known is what the next one takes)
}

// ---- Pictures that wait for their refresh: one goes out in each, however late they are; when too many wait a generated one goes, not a real one ----
void OnePictureARefresh() {
	Begin("OnePictureARefresh", 0, {Maker::Fsr3});
	Side side;
	int  shown = 0;
	const auto tick = [&] {
		g.now += 1.0 / 60;
		CHECK(!side.framegen.Tick({}));
	};
	for (int i = 0; i < 40; i++) {
		tick();
		if (i % 2 == 0) side.Flip(side.NewFrame());
		(void)side.framegen.ShowPending();
	}
	const size_t before = g.shown.size();
	for (int i = 0; i < 4; i++) side.Flip(side.NewFrame()); // four flips in one refresh (videoOut takes one: the worst there can be)
	for (int i = 0; i < 6; i++) tick(); // refreshes that nobody was awake for: all four are due
	for (int i = 0; i < 12; i++) {
		if (side.framegen.ShowPending()) shown++;
		CHECK(!side.framegen.ShowPending());
		tick();
	}
	CHECK(shown >= 3 && !side.framegen.HoldsReal() && g.shown.size() == before + 4); // the game's frames are all there
	side.Clear();
}

// ---- KYTY_PRESENT_SIG's lines: the pictures in the order and with the time they were handed over, whenever they were drawn ----
void NotedWhenHandedOver() {
	HandedQueue<char>  q;
	uint64_t           done = 0; // the GPU has finished all submissions up to this one
	std::string        lines, dropped;
	std::vector<double> times;
	const auto         collect = [&] {
		q.Collect([&](uint64_t tick) { return tick <= done; },
		          [&](char what, uint64_t serial, double time) {
			          CHECK(serial == static_cast<uint64_t>(what - 'a' + 1));
			          lines += what;
			          times.push_back(time);
		          },
		          [&](char what) { dropped += what; });
	};
	g_case = "NotedWhenHandedOver";
	CHECK(!q.Knows(1));
	q.Drawn(2, 'b'); // a generated picture, handed over, and its real frame (an older number) drawn ahead
	q.Submitted(10);
	q.Handed(2, 5.0);
	q.Handed(2, 5.001); // (shown once more: it keeps its time)
	q.Drawn(1, 'a');
	q.Submitted(11);
	CHECK(q.Knows(1) && q.Knows(2) && !q.Knows(3));
	collect();
	CHECK(lines.empty()); // on the GPU still
	done = 11;
	collect();
	CHECK(lines == "b" && q.Knows(2)); // the real frame waits for its time; the one on screen may be drawn again
	q.Handed(1, 5.016);
	collect();
	CHECK(lines == "ba" && times == (std::vector<double> {5.0, 5.016}) && !q.Knows(2) && q.Knows(1));
	q.Handed(1, 5.02); // shown once more: no line
	q.Drawn(3, 'c');   // drawn ahead for a flip that is never shown
	q.Submitted(12);
	q.Drawn(4, 'd');
	q.Submitted(13);
	q.Handed(4, 5.05);
	q.Handed(9, 5.06); // one that was not noted
	done = 12;
	collect();
	CHECK(dropped == "c" && lines == "ba");
	done = 13;
	collect();
	CHECK(lines == "bad" && times.back() == 5.05);
	q.Drawn(5, 'e'); // handed over before it is known to be submitted: not written
	q.Handed(5, 6.0);
	done = ~uint64_t {0};
	collect();
	CHECK(lines == "bad");
	q.Submitted(14);
	collect();
	CHECK(lines == "bade");
}

// ---- The lines of every 5 seconds tell the one from the other ----
void EvennessIsTold() {
	const std::string path = std::filesystem::temp_directory_path() / ("kyty-told-" + std::to_string(::getpid()));
	double            drawing = 0.0006;
	int               refuse  = 0;
	bool              rushes  = false; // every fifth frame comes long before its time
	const auto        told = [&](const Choice& choice, const PaceSettings& pace, bool vrr) { // the last line of the pacing
		Begin("EvennessIsTold", 0, choice);
		g.latency = 0.005;
		g.drawing = drawing;
		g.refuse  = refuse;
		CHECK(std::freopen(path.c_str(), "w", stderr) != nullptr);
		Side side(pace);
		if (vrr) {
			PlayVrr(side, [&](int i) { return (rushes ? i % 5 == 0 : i == 330 && drawing < 0.001) ? 0.012 : 1.0 / 30; }, rushes ? 600 : 480); // (one frame comes long before its time)
		} else {
			PlayFixed(side, 1.0 / 30, 480, 60);
		}
		side.Clear();
		CHECK(std::freopen("/dev/null", "w", stderr) != nullptr);
		std::ifstream file(path);
		std::string   last;
		for (std::string line; std::getline(file, line);) {
			if (line.starts_with("[frame generation] pacing: ") && line.find("between pictures") != std::string::npos) last = line;
		}
		return last;
	};
	const auto numbers = [](const std::string& line) {
		std::array<double, 3> n {};
		CHECK(std::sscanf(line.c_str(), "[frame generation] pacing: %lf ms between pictures (90 %% within %lf-%lf)", &n[0], &n[1], &n[2]) == 3);
		return n;
	};
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		const std::string line = told({maker}, {}, true), old = told({maker}, kUnpaced, true), fixed = told({maker}, {}, false);
		const auto [mean, low, high] = numbers(line);
		CHECK(std::abs(mean - 16.7) < 0.3 && low > 15.6 && high < 17.8);
		unsigned long long on_time = 0, early = 0, late = 0;
		CHECK(std::sscanf(line.c_str() + line.find("real frames:"), "real frames: %llu at their time, %llu early (the next flip came first), %llu late", &on_time, &early, &late) == 3);
		CHECK(on_time > 140 && early == 1 && late == 0);
		CHECK(numbers(old)[1] < 1 && numbers(old)[2] > 32 && old.find("real frames") == std::string::npos);
		CHECK(numbers(fixed)[1] > 15.9 && numbers(fixed)[2] < 17.5 && fixed.find("real frames") == std::string::npos); // they have no time there
		CHECK(fixed.find("; refreshes held (generated/real): 1/1 100 %") != std::string::npos && line.find("held") == std::string::npos);
	}
	CHECK(!told({Maker::Fsr3, true}, {}, true).empty());
	drawing = 0.0045; // the present thread needs longer than the lead may be, and draws at the frame's time
	const std::string late = told({Maker::Fsr3}, {.draw_ahead = false}, true);
	CHECK(late.find(" 0 at their time, 0 early (the next flip came first), 1") != std::string::npos); // (over a hundred)
	drawing = 0.0006;
	rushes  = true; // what those taught would undo the lead: it makes up for the drawing all the same
	const std::string rushed = told({Maker::Fsr3}, {.draw_ahead = false}, true);
	double            lead   = 0;
	CHECK(std::sscanf(rushed.c_str() + rushed.find("lead "), "lead %lf ms", &lead) == 1 && lead > 0.5 && rushed.find(" 0 early") == std::string::npos);
	rushes = false;
	refuse = 20; // frames that the generator refuses are shown by themselves: the time to them and from them is not frame generation's
	CHECK(numbers(told({Maker::Fsr3}, {}, true))[2] < 25);
	std::filesystem::remove(path);
}

// ---- Not paced, at a fixed refresh rate: the real frame at the tick after its generated one, and the next flip has to wait for it ----
void FixedRefreshUnpaced() {
	for (const uint32_t hz: {60u, 120u}) {
		for (const double fps: {24.0, 30.0, 40.0, 60.0, 120.0}) {
			for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
				Begin("FixedRefreshUnpaced", 0, {maker});
				g.latency          = 0.005;
				const double start = g.now;
				Side         side(kUnpaced);
				PlayFixed(side, 1 / fps, 300, hz);
				side.Clear();
				CHECK(g.handed.size() > 500);
				const auto tick = [&](size_t i) { return std::lround(std::floor((g.handed[i].at - start) * hz)); };
				for (size_t i = 0; i + 1 < g.handed.size(); i++) {
					CHECK(!g.handed[i].generated || (!g.handed[i + 1].generated && tick(i + 1) == tick(i) + 1));
					CHECK(!g.handed[i].ahead);
				}
			}
		}
	}
}

// ---- VRR goes off during play: the pacing ends with it ----
void DisplayThatStopsFollowing() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		Begin("DisplayThatStopsFollowing", 0, {maker});
		g.latency = 0.005;
		Side side;
		PlayVrr(side, [](int) { return 1.0 / 30; }, 100);
		CHECK(std::ranges::count_if(g.handed, [](const auto& h) { return h.ahead; }) > 90);
		g.handed.clear();
		g.screen = {};
		PlayFixed(side, 1.0 / 30, 100, 60);
		CHECK(g.handed.size() > 190 && std::ranges::count_if(g.handed, [](const auto& h) { return h.ahead; }) > 90); // (drawn ahead here too)
		for (size_t i = 6; i + 1 < g.handed.size(); i++) {
			CHECK(g.handed[i].generated != g.handed[i + 1].generated && std::abs(g.handed[i + 1].shown - g.handed[i].shown - 1.0 / 60) < 0.006);
		}
		g.handed.clear();
		g.screen = {};
		PlayVrr(side, [](int) { return 1.0 / 30; }, 100); // and on again
		CHECK(std::ranges::count_if(g.handed, [](const auto& h) { return h.ahead; }) > 90);
		side.Clear();
	}
}

// ---- A generator that makes nothing does not keep the game at half the refresh rate ----
void GeneratorThatMakesNothing() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		Begin("GeneratorThatMakesNothing", 0, {maker});
		Side       side(kUnpaced); // (else no flip waits for it, at any rate)
		const auto held_back = [&side](bool readable) {
			int held = 0;
			for (int i = 0; i < 200; i++) {
				Frame& f = side.NewFrame();
				if (!readable) f.image.usage = {};
				side.Flip(f);
				held += side.framegen.ShowPending() ? 1 : 0;
			}
			return held;
		};
		CHECK(held_back(false) == 0); // it is not even given these
		g.refuse = 100;
		CHECK(held_back(true) == Picture::FrameGen::DoubleCadence::kHeldBack);
		g.refuse = 0;
		side.Flip(side.NewFrame()); // (the first one it can read begins a history)
		(void)side.framegen.ShowPending();
		side.Flip(side.NewFrame());
		CHECK(side.framegen.ShowPending() && g.shown_generated >= 1);
		side.Clear();
	}
}

// ---- At fixed 2x, a frame that cannot be read (a blank one, at a loading screen): no picture is made between those before and after it ----
void NothingAcrossAGap() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const bool blank: {true, false}) {
			Begin("NothingAcrossAGap", blank ? 1 : 0, {maker});
			Side       side;
			const auto made = [&](bool readable) { // for this flip
				const int before = g.shown_generated;
				Frame&    f      = side.NewFrame();
				if (!readable && blank) f.blank = true;
				if (!readable && !blank) f.image.usage = {};
				g.now += 1.0 / 30;
				side.Flip(f);
				for (int i = 0; i < 4; i++) { // (all that waits goes out)
					g.now += 1.0 / 240;
					if (!side.framegen.Tick({})) (void)side.framegen.ShowPending();
				}
				return g.shown_generated - before;
			};
			for (int i = 0; i < 10; i++) (void)made(true);
			CHECK(made(true) == 1);
			CHECK(made(false) == 0 && made(true) == 0 && made(true) == 1);
			side.Clear();
		}
	}
}

// ---- Frames that come close together: a generator that wants every pair gets those too that no vblank saw, in order, and starts over once only ----
void EveryPair() {
	int starts[2] {}, made[2] {};
	for (const int at_once: {4, 6}) { // more than may wait: those that are given up as they arrive
		Begin("EveryPair", at_once, {Maker::Helix, true});
		Side side;
		for (int i = 0; i < 240; i++) {
			g.now += 1.0 / 60;
			for (int k = i % 8 == 0 ? at_once : i % 2 == 0 ? 1 : 0; k > 0; k--) side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.resets == 1 && g.shown_generated > 0);
		g.Allow({});
		side.Flip(side.NewFrame());
		side.Clear();
	}
	for (const bool every: {false, true}) {
		Begin("EveryPair", every ? 1 : 0, {every ? Maker::Helix : Maker::Mako, true});
		Side side;
		for (int i = 0; i < 240; i++) { // four vblanks with a frame on the first, and two at once before the third
			g.now += 1.0 / 60;
			if (i % 4 == 0 || i % 4 == 2) side.Flip(side.NewFrame());
			if (i % 4 == 2) side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		starts[every ? 1 : 0] = g.resets;
		made[every ? 1 : 0]   = g.shown_generated;
		g.Allow({});
		side.Flip(side.NewFrame()); // (it checks that no guides are out)
		side.Clear();
	}
	CHECK(starts[0] > 10 && starts[1] == 1);
	CHECK(made[1] >= made[0] - 1); // (the first pair of a history has none)
}

// ---- A generator whose pictures come later: they are put in while the display's clock runs, and the present thread does not stand still for them ----
void PicturesThatCome() {
	struct Case {
		bool   dynamic, vrr;
		double program;
		bool   no_wait; // the present thread stands still for it at no time: never at 2x; at the dynamic cadence where the program is through before the next frame
	};
	for (const Case& c: {Case {true, false, 0.006, true}, Case {true, true, 0.006, true}, Case {false, false, 0.006, true}, Case {true, false, 0.013, true}, Case {true, false, 0.03, false},
	                     Case {false, false, 0.03, true}, Case {true, true, 1.0, false}, Case {false, true, 0.006, true}, Case {false, true, 0.03, true}, Case {false, false, 0.05, true},
	                     Case {false, true, 0.05, true}, Case {false, true, 1.0, true}, Case {false, false, 1.0, true}}) {
		Begin("PicturesThatCome", static_cast<int>(c.program * 1000) + (c.dynamic ? 1000 : 0) + (c.vrr ? 2000 : 0), {Maker::Helix, c.dynamic});
		g.latency = 0.001;
		g.program = 0.001; // (it starts: until its time is known a picture is shown when it is there)
		Side side;
		const auto play = [&](int frames) {
			if (c.vrr) {
				PlayVrr(side, [](int) { return 1 / 30.0; }, frames, 60);
			} else {
				PlayFixed(side, 1 / 30.0, frames, 60);
			}
		};
		play(60);
		g.program = c.program;
		play(60);
		const int waits = g.waits, copied = g.copied;
		play(120);
		if (c.program < 0.03 || (c.program < 0.05 && !(c.vrr && !c.dynamic))) CHECK(g.copied > copied + 60);
		if (c.no_wait) CHECK(g.waits == waits);
		g.Allow({}); // (one can still be on its way)
		side.Flip(side.NewFrame());
		side.Clear();
	}
	// It ends while one is on its way.
	for (const bool dynamic: {false, true}) {
		Begin("PicturesThatCome", dynamic ? 2 : 1, {Maker::Helix, dynamic});
		g.program = 0.02;
		Side side;
		for (int i = 0; i < 40; i++) {
			g.now += 1.0 / 60;
			if (i % 2 == 0) side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
			if (i == 30) g.ended = true;
		}
		CHECK(g.losses == 1 && g.generators == 0 && g.sets.empty() && g.asked > 5);
		side.Clear();
	}
}

// ---- 2x with VRR and a program that is slow: the game's frames do not wait for it, and the player reads why no picture comes ----
void ProgramThatIsTooSlow() {
	struct Case {
		double interval, hz, program;
		bool   shown; // there is time for its pictures
	};
	for (const Case& c: {Case {1 / 30.0, 120, 0.008, true}, Case {1 / 30.0, 120, 0.022, true}, Case {1 / 30.0, 120, 0.032, false}, Case {1 / 30.0, 120, 0.045, false}, Case {1 / 30.0, 120, 1.0, false},
	                     Case {1 / 60.0, 165, 0.010, true}, Case {1 / 60.0, 165, 0.016, false}, Case {1 / 60.0, 165, 0.030, false}}) {
		Begin("ProgramThatIsTooSlow", static_cast<int>(c.program * 1000 + 100 / c.interval), {Maker::Helix});
		g.latency = 0.001;
		g.program = 0.004;
		Side       side;
		const auto play = [&](double program, int frames) { // the longest that one of the game's frames was behind its flip, any and one without a picture; how many pictures were shown
			g.program            = program;
			const int    before  = g.shown_generated;
			const size_t from    = g.handed.size();
			g.broke = Trouble::None;
			PlayVrr(side, [&](int) { return c.interval; }, frames, c.hz);
			double longest = 0, alone = 0;
			for (size_t i = from; i < g.handed.size(); i++) {
				const auto& h = g.handed[i];
				if (h.generated) continue;
				const double behind = h.at - g.taken[static_cast<uint64_t>(g.content[h.serial])];
				longest             = std::max(longest, behind);
				if (i > 0 && !g.handed[i - 1].generated) alone = std::max(alone, behind);
			}
			return std::array {longest, alone, static_cast<double>(g.shown_generated - before)};
		};
		CHECK(play(0.004, 200)[2] > 180 && g.broke == Trouble::None);
		const double first = play(c.program, 100)[1]; // (it learns how long they take)
		if (!c.shown) CHECK(first < c.interval - 0.5 / c.hz + 0.0013); // one that is late costs its real frame no more than the time that this one would have had (and what looking and drawing take)
		const int  waits = g.waits;
		const auto [longest, alone, shown] = play(c.program, 400);
		CHECK(g.waits == waits && std::max(longest, alone) < c.interval + 0.001);
		if (c.shown) {
			CHECK(shown > 380 && g.broke == Trouble::None);
		} else {
			CHECK(shown <= 4 && g.broke == Trouble::TooSlow);
			int late = 0; // the game's frames go out at their flips, but for one picture a second that is made to see whether it is still so
			for (size_t i = g.handed.size() - 300; i < g.handed.size(); i++) late += g.handed[i].at - g.taken[static_cast<uint64_t>(g.content[g.handed[i].serial])] > 0.002 ? 1 : 0;
			CHECK(late <= 300 * c.interval + 2);
		}
		(void)play(0.004, static_cast<int>(8 / c.interval)); // it is fast again
		CHECK(play(0.004, 200)[2] > 180 && g.broke == Trouble::None);
		g.Allow({});
		side.Flip(side.NewFrame());
		side.Clear();
	}
}

// ---- A game that is held at half the display's rate for its pictures (gameHold.h) is let go when none come, and faster then: the program is judged by the held game ----
void ProgramThatIsFastEnoughForAHeldGame() {
	Begin("ProgramThatIsFastEnoughForAHeldGame", 0, {Maker::Helix});
	g.latency = 0.001;
	Side       side;
	const auto play = [&](double program, int frames) {
		g.program        = program;
		const int before = g.shown_generated;
		PlayVrr(side, [](int) { return 1 / 45.0; }, frames, 60);
		return g.shown_generated - before;
	};
	CHECK(play(0.016, 200) > 150 && g.hold > 0);
	(void)play(0.060, 400);
	CHECK(play(0.060, 200) <= 4 && g.hold == 0);
	(void)play(0.016, 400);
	CHECK(play(0.016, 200) > 150 && g.hold > 0);
	// Let go, the game fills the GPU, and the program waits behind its next frame: fast enough for the held one alone (PPSA38500, the helper on the graphics queue).
	const auto beside = [&](int frames, double held) {
		struct Seen {
			int shown = 0, held = 0, times = 0, longest = 0; // the game's frames that it was held for, how often, and the most in a row
		} seen;
		const int before = g.shown_generated;
		int       row    = 0;
		PlayVrr(side, [&](int) {
			g.program = g.hold > 0 ? held : 0.040;
			row       = g.hold > 0 ? row + 1 : 0;
			seen.held += row > 0 ? 1 : 0;
			seen.times += row == 1 ? 1 : 0;
			seen.longest = std::max(seen.longest, row);
			return 1 / 45.0;
		}, frames, 60);
		seen.shown = g.shown_generated - before;
		return seen;
	};
	(void)play(0.060, 400); // something else for a while
	(void)beside(1200, 0.012);
	CHECK(beside(200, 0.012).shown > 150 && g.hold > 0);
	for (const double program: {0.026, 0.045, 0.200}) { // and one that is too slow for that as well: the game is held for a few frames, seldom
		(void)beside(100, 0.012);
		(void)beside(100, program); // (the last pictures)
		const auto seen = beside(2700, program); // a minute
		std::printf("  too slow at %.0f ms: in 60 s held %d times, %d frames, at most %d in a row; %d pictures\n", program * 1e3, seen.times, seen.held, seen.longest, seen.shown);
		CHECK(seen.shown <= 4 && seen.times <= 6 && seen.longest <= 12);
		(void)beside(8000, 0.012);
		CHECK(beside(200, 0.012).shown > 150);
	}
	// At the limit: fast enough each time that it is tried, and too slow as soon as its pictures are shown. The game is not held and let go all the time for that.
	int        since = 0, last = 0, held = 0, changes = 0; // since: frames without a picture
	const auto limit = [&](int frames) {
		held = 0, changes = g.holds;
		PlayVrr(side, [&](int) {
			since     = g.shown_generated != std::exchange(last, g.shown_generated) ? 0 : since + 1;
			g.program = since > 3 ? 0.012 : 0.040;
			held += g.hold > 0 ? 1 : 0;
			return 1 / 45.0;
		}, frames, 60);
		changes = g.holds - changes;
		std::printf("  at the limit: of %d frames held %d, %d changes\n", frames, held, changes);
	};
	(void)beside(1200, 0.012);
	limit(2700);
	CHECK(held <= 120 && changes <= 14);
	limit(2700); // the next minute
	CHECK(held <= 40 && changes <= 4);
	(void)beside(8000, 0.012); // and in time again, for good
	(void)beside(100, 0.045);
	(void)beside(150, 0.012);
	CHECK(beside(100, 0.012).shown > 80); // (the waits are short again)
	// A loading screen while it is too slow: frames that the generator does not take are not the program's fault, and nothing says so.
	(void)beside(100, 0.012);
	(void)beside(60, 0.045);
	int row = 0; // the game's frames that it is held for after the screen has begun, in the middle of a try
	PlayVrr(side, [&](int) {
		g.program = 0.200; // (no answer to the try before that)
		if (g.hold > 0) g.refuse = 100;
		row += g.hold > 0 ? 1 : 0;
		return 1 / 45.0;
	}, 400, 60);
	CHECK(g.refuse == 100 && row <= 12);
	std::printf("  a loading screen in a try: held for %d frames\n", row);
	g.broke = Trouble::None;
	(void)beside(200, 0.045);
	CHECK(g.broke == Trouble::None && g.hold == 0);
	g.refuse = 0;
	// The program is fast enough only while the GPU has time left, which a held game leaves it once its frames wait in line (the BC-250 with the helper on the graphics queue).
	for (const int hz: {32, 39, 50}) {
		int        pictures = 0, longest = 0;
		row              = 0;
		const auto full = [&](int frames) {
			pictures = g.shown_generated;
			PlayVrr(side, [&](int) {
				g.program = g.hold > 0 && g.work < 0.0325 ? 0.012 : 0.040;
				row       = g.hold > 0 ? row + 1 : 0;
				longest   = std::max(longest, row);
				return 1.0 / hz;
			}, frames, 60);
			pictures = g.shown_generated - pictures;
		};
		(void)beside(400, 0.200); // (a spell)
		full(hz * 20);
		full(hz * 5);
		std::printf("  a full GPU, %d frames a second: %d pictures in the last %d frames; held for %d in a row\n", hz, pictures, hz * 5, longest);
		CHECK(pictures > hz * 3); // (GameHold can look for a second whether the game reaches the display by itself)
	}
	// A hiccup among sixty frames, one late picture or three in a row: the others go on.
	for (const auto& [late, frames]: {std::pair {0.030, 1}, std::pair {0.045, 1}, std::pair {0.090, 1}, std::pair {0.045, 3}, std::pair {0.100, 3}}) {
		(void)beside(1200, 0.012);
		const int before = g.shown_generated;
		int       n      = 0;
		PlayVrr(side, [&](int) { return g.program = ++n % 60 < frames ? late : 0.012, 1.0 / 45; }, 1200, 60);
		std::printf("  hiccup, %d of 60 frames, %.0f ms: %d pictures beside 1200 frames\n", frames, late * 1e3, g.shown_generated - before);
		CHECK(g.shown_generated - before > 1200 - 20 * (frames + 6));
	}
	g.Allow({});
	side.Flip(side.NewFrame());
	side.Clear();
}

// ---- Its program ends in the middle of a picture: that one is never shown, though the program says that it is through with it, and the game's frame behind it is ----
void ProgramThatEndsAtAPicture() {
	for (const bool dynamic: {false, true}) {
		for (const bool vrr: {false, true}) {
			for (const PaceMode mode: {PaceMode::Midway, PaceMode::Off}) {
				Begin("ProgramThatEndsAtAPicture", (dynamic ? 1 : 0) + (vrr ? 2 : 0) + (mode == PaceMode::Off ? 4 : 0), {Maker::Helix, dynamic});
				g.latency = 0.001;
				g.program = 0.008;
				Side       side {{.mode = mode}};
				const auto play = [&](int frames) {
					if (vrr) {
						PlayVrr(side, [](int) { return 1 / 30.0; }, frames, 120);
					} else {
						PlayFixed(side, 1 / 30.0, frames, 60);
					}
				};
				play(40);
				CHECK(g.shown_generated > 20);
				g.ends_at = g.asked + 1; // (HelixSR's stand-in checks that nothing is copied after that, and Show that no frame without its picture is shown)
				const size_t before = g.shown.size();
				play(40);
				CHECK(g.ended && g.losses == 1 && g.generators == 0 && g.sets.empty() && g.shown.size() >= before + 37);
				side.Clear();
			}
		}
	}
}

// ---- The dynamic cadence's delay becomes shorter while a picture still waits for the old one: nothing is due that is not shown ----
void DelayThatBecomesShorter() {
	Begin("DelayThatBecomesShorter", 0, {Maker::Helix, true});
	g.latency = 0.001;
	Side side;
	for (int i = 0; i < 600; i++) {
		const double next    = g.now + 1.0 / 120;
		const bool   follows = i / 25 % 2 == 0; // (the display begins and stops to follow the pictures: the two learn the delay each for itself)
		g.program            = i % 200 < 25 ? 0.002 : 0.024;
		if (i % 4 == 0 && i % 90 < 60) side.Flip(side.NewFrame());
		(void)side.framegen.Vblank();
		for (int looks = 0; g.now < next; looks++) {
			CHECK(looks < 100);
			const double in = follows ? side.framegen.PendingIn(1.0 / 120) : side.framegen.SlotIn();
			if (in <= 0) {
				CHECK(side.framegen.ShowPending());
				g.now += 1e-6;
			} else {
				g.now = std::min(g.now + in + 1e-6, next);
			}
		}
	}
	CHECK(g.shown_generated > 20);
	g.Allow({});
	side.Flip(side.NewFrame());
	side.Clear();
}

// ---- A pair that is not taken keeps no guides ----
void PairThatIsNotTaken() {
	Begin("PairThatIsNotTaken", 0, {Maker::Mako, true});
	Side side;
	g.no_first = true;
	for (int i = 0; i < 40; i++) {
		g.now += 1.0 / 60;
		if (i % 2 == 0) side.Flip(side.NewFrame());
		(void)side.framegen.Vblank();
	}
	CHECK(g.generators == 1 && g.shown_generated == 0);
	g.Allow({});
	side.Flip(side.NewFrame()); // (it checks that no guides are out)
	side.Clear();
}

// ---- A grant that ends: at the next vblank nothing is left, though the game does not flip any more ----
void GrantThatEnds() {
	for (const Choice& choice: kChoices) {
		if (choice.maker == Maker::None) continue;
		Begin("GrantThatEnds", 0, choice);
		Side side;
		for (int i = 0; i < 8; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.generators == 1 && g.made == 1);
		g.Allow({});
		(void)side.framegen.Vblank();
		CHECK(g.generators == 0 && !g.held && g.spare_frames == 0 && g.sets.empty() && !side.framegen.Dynamic());
		g.Allow(choice); // back: a new generator, and no history of the old one
		const int resets = g.resets;
		for (int i = 0; i < 8; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.made == 2 && (!choice.dynamic || g.resets == resets + 1));
		g.Allow(choice);
		g.revoked = true; // taken back while the presenter was about to make another: it makes none
		for (int i = 0; i < 4; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		CHECK(g.made == 2 && g.generators == 0 && !g.held);
		g.Allow({});
		side.Clear();
	}
}
// ---- A generator that ends by itself, between two flips or at its start: the stage hears of it once, everything goes, and none is made again ----
void GeneratorThatEnds() {
	for (const Choice& choice: {Choice {Maker::Mako}, Choice {Maker::Mako, true}, Choice {Maker::Helix}, Choice {Maker::Helix, true}}) {
		for (const bool flips: {true, false}) {
			for (const bool at_start: {true, false}) {
				Begin("GeneratorThatEnds", 0, choice);
				Side       side;
				const auto step = [&](bool flip) {
					g.now += 1.0 / 30;
					if (flip) side.Flip(side.NewFrame());
					(void)side.framegen.Vblank();
				};
				if (!at_start) {
					for (int i = 0; i < 8; i++) step(true);
					CHECK(g.generators == 1 && g.made == 1);
				}
				g.ended     = true;
				using Picture::FrameGen::Ended;
				const Ended how = !flips ? Ended::ForGood : at_start ? Ended::Refused : Ended::Late;
				g.ends          = how;
				step(flips || at_start);
				CHECK(g.lost == how);
				CHECK(g.losses == 1 && g.generators == 0 && !g.held && g.spare_frames == 0 && g.sets.empty());
				for (int i = 0; i < 8; i++) step(true);
				CHECK(g.losses == 1 && g.made == 1);
				g.ended = false;
				g.Allow(choice); // chosen again
				for (int i = 0; i < 8; i++) step(true);
				CHECK(g.made == 2 && g.generators == 1);
				g.ended = true; // and another choice at the same moment: that one's grant stays
				g.Allow({Maker::Fsr3});
				step(true);
				CHECK(g.losses == 1 && g.made == 3 && g.generators == 1 && g.grant.choice.maker == Maker::Fsr3);
				g.Allow({});
				side.Clear();
			}
		}
	}
}
// ---- A generator that is not there yet: the game's frames are shown as they come, each at its flip, until it is ----
void GeneratorThatStarts() {
	for (const Choice& choice: {Choice {Maker::Mako}, Choice {Maker::Mako, true}}) {
		for (const bool vrr: {false, true}) {
			Begin("GeneratorThatStarts", vrr ? 1 : 0, choice);
			Side       side;
			const auto play = [&](bool ready, int frames) { // 30 frames a second on 60 Hz, or on a screen that follows them; how many pictures were made
				g.ready              = ready;
				const int    before  = g.shown_generated;
				const size_t shown   = g.shown.size();
				if (vrr) {
					PlayVrr(side, [](int) { return 1.0 / 30; }, frames);
				} else {
					PlayFixed(side, 1.0 / 30, frames, 60);
				}
				CHECK(g.shown.size() + 3 >= shown + static_cast<size_t>(frames)); // (the last ones can still wait for their refresh)
				return g.shown_generated - before;
			};
			CHECK(play(false, 100) == 0 && g.generators == 1 && g.made == 1 && g.losses == 0 && g.sets.empty());
			if (!choice.dynamic) CHECK(!side.framegen.HoldsReal()); // none waits for a picture that nobody makes
			CHECK(play(true, 40) >= 30 && g.made == 1);
			CHECK(play(false, 40) <= 2 && g.losses == 0); // it waits for its program
			CHECK(play(true, 40) >= 30 && g.made == 1);
			g.Allow({});
			side.Clear();
		}
	}
}
// ---- MAKO FG's own program makes only the frame halfway: it is not started for the dynamic cadence, and the player reads why nothing comes ----
void ProgramThatIsNotDynamic() {
	Begin("ProgramThatIsNotDynamic", 0, {Maker::Mako, true});
	MakoVariant::SetCurrent(MakoVariant::Kind::Program);
	Side       side;
	const auto flips = [&] {
		for (int i = 0; i < 20; i++) {
			g.now += 1.0 / 30;
			side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
	};
	flips();
	CHECK(g.made == 0 && !g.held && g.broke == Trouble::OnlyDouble && g.shown_generated == 0 && g.shown.size() >= 18 && g.sets.empty());
	g.broke = Trouble::None;
	g.Allow({Maker::Mako});
	flips();
	CHECK(g.made == 1 && g.broke == Trouble::None);
	g.Allow({Maker::Fsr3, true}); // (the variant is of no concern to it)
	flips();
	CHECK(g.made == 2 && g.broke == Trouble::None);
	MakoVariant::SetCurrent(MakoVariant::Kind::Flow);
	g.Allow({Maker::Mako, true, 1});
	flips();
	CHECK(g.made == 3 && g.broke == Trouble::None);
	g.Allow({});
	side.Clear();
}
// ---- The stage hears of another size before a generator gets a frame of it, and once ----
void FramesOfAnotherSize() {
	for (const Choice& choice: kChoices) {
		if (choice.maker == Maker::None) continue;
		Begin("FramesOfAnotherSize", 0, choice);
		g.largest = {1920, 1080};
		Side       side;
		const auto flips = [&](vk::Extent2D size) {
			side.size = size;
			for (int i = 0; i < 4; i++) {
				g.now += 1.0 / 30;
				side.Flip(side.NewFrame());
				(void)side.framegen.Vblank();
			}
		};
		flips({1280, 720});
		flips({1920, 1080});
		CHECK(g.generators == 1);
		side.size = {3840, 2160};
		side.Flip(side.NewFrame());
		CHECK(g.generators == 0 && g.sizes == (std::vector<Picture::Size> {{1280, 720}, {1920, 1080}, {3840, 2160}}));
		side.Clear();
	}
}

// ---- At fixed 2x with VRR the vblanks follow the game's flips: the dynamic cadence does not take them for its own ----
void VblanksBeforeTheDynamicCadence() {
	const auto phases = [](bool vblanks) {
		Begin("VblanksBeforeTheDynamicCadence", 0, {Maker::Fsr3});
		Side side;
		for (int i = 0; i < 60; i++) {
			g.now += i % 2 == 0 ? 1.0 / 24 : 1.0 / 40;
			side.Flip(side.NewFrame());
			if (vblanks) (void)side.framegen.Vblank();
		}
		g.Allow({Maker::Fsr3, true});
		for (int i = 0; i < 120; i++) { // 30 frames a second on 120 Hz
			g.now += 1.0 / 120;
			if (i % 4 == 0) side.Flip(side.NewFrame());
			(void)side.framegen.Vblank();
		}
		side.Clear();
		return g.phases;
	};
	const auto without = phases(false);
	CHECK(without.size() > 60 && phases(true) == without);
}
} // namespace

int main() {
	Picture::MonoSetSource([] { return g.now; });
	std::freopen("/dev/null", "w", stderr); // (the presenter's own lines)
	for (int seed = 0; seed < 600; seed++) AnyDisplay(seed);
	for (int seed = 0; seed < 600; seed++) AnyDisplay(seed, std::array {0.02, 0.035, 0.06}[seed % 3]); // (a loaded GPU: pictures wait for vblanks)
	FrameThatIsDueAgain();
	HeldBackUntilDone();
	VrrComesOnWhileSomeWait();
	GivenUpFrameTakesItsTime();
	RealFrameMidwayWithVrr();
	ShortestRefreshOfAnyDisplay();
	LeavesTheFrameToTheCaller();
	EachPaceSettingHolds();
	OnePictureARefresh();
	NotedWhenHandedOver();
	EvennessIsTold();
	FixedRefreshUnpaced();
	DisplayThatStopsFollowing();
	GeneratorThatMakesNothing();
	NothingAcrossAGap();
	EveryPair();
	PicturesThatCome();
	ProgramThatIsTooSlow();
	ProgramThatIsFastEnoughForAHeldGame();
	ProgramThatEndsAtAPicture();
	DelayThatBecomesShorter();
	PairThatIsNotTaken();
	GrantThatEnds();
	GeneratorThatEnds();
	GeneratorThatStarts();
	ProgramThatIsNotDynamic();
	FramesOfAnotherSize();
	VblanksBeforeTheDynamicCadence();
	CHECK(World::marked_generated > 100000 && World::unmarked < World::marked_generated / 100);
	CHECK(World::behind > 100000); // (a generator was given frames that something had touched)
	std::printf("PresenterFrameGenTests: ok\n");
}
