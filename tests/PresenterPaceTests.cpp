// How even the pictures are on a scripted screen: every kind of display and game, with frame generation and without, and VRR against the fixed refresh
// rate. The parity that is asked for: at a fixed rate the times a picture stands on the screen are spread no wider than with VRR, and one refresh; and
// where the game is steady the refreshes a picture is held are a steady pattern. TABLE=1 in the environment prints what is seen.
#include "presenterWorld.h"

#include <numeric>
#include <tuple>

namespace {
struct Seen {
	double pictures = 0, frames = 0;      // a second on the screen: all, and the game's own
	double low = 0, high = 0;             // 90 % of the pictures stand between these, in seconds
	double off = 0;                       // how far a picture's time on the screen is from its place in the game's time, the mean, in seconds
	bool   steady = false;                // the refreshes they are held for
	std::string held;                     // the first dozen of those, at a fixed rate
};

// The refreshes each picture is held for are a steady row: any few in a row take the same time or one refresh more or less, a dozen two at most.
bool Steady(const std::vector<int>& held) {
	for (size_t n = 1; n <= 12 && n < held.size(); n++) {
		int sum = std::accumulate(held.begin(), held.begin() + static_cast<std::ptrdiff_t>(n), 0), least = sum, most = sum;
		for (size_t i = n; i < held.size(); i++) {
			sum += held[i] - held[i - n];
			least = std::min(least, sum);
			most  = std::max(most, sum);
		}
		if (most - least > (n <= 4 ? 1 : 2)) return false;
	}
	return true;
}

// What the screen shows of all it was handed. `began`: the moment each of the game's frames shows; a generated picture shows one between two of them.
Seen Look(const std::vector<double>& began) {
	struct Picture {
		double at, content;
		bool   real;
	};
	std::vector<Picture> all;
	double               before = 0;
	for (const auto& h: g.handed) {
		const double frame = g.content.at(h.serial) - 1; // (they count from 1)
		const size_t from  = static_cast<size_t>(std::max(std::floor(frame), 0.0));
		all.push_back({h.ready, began[from] + (frame - static_cast<double>(from)) * (began[from + 1] - began[from]), !h.generated});
	}
	std::vector<Picture> shown;
	for (size_t i = 0; i < all.size(); i++) {
		const double t = g.screen.Shows(all[i].at, before);
		if (g.screen.newest && i + 1 < all.size() && g.screen.Shows(all[i + 1].at, before) <= t + 1e-6) continue; // a newer one is there by then
		shown.push_back({t, all[i].content, all[i].real});
		before = t;
	}
	Seen s;
	const size_t skip = shown.size() / 2;
	std::vector<double> stood;
	std::vector<int>    held;
	double              mean = 0;
	int                 real = 0;
	for (size_t i = skip; i + 1 < shown.size() - 4; i++) {
		stood.push_back(shown[i + 1].at - shown[i].at);
		if (g.screen.refresh > 0) held.push_back(static_cast<int>(std::lround(stood.back() / g.screen.refresh)));
		mean += shown[i].at - shown[i].content;
		real += shown[i].real ? 1 : 0;
	}
	const double n = static_cast<double>(stood.size()), time = std::accumulate(stood.begin(), stood.end(), 0.0);
	for (size_t i = skip; i + 1 < shown.size() - 4; i++) s.off += std::abs(shown[i].at - shown[i].content - mean / n) / n;
	s.pictures = n / time;
	s.frames   = real / time;
	s.steady   = Steady(held);
	for (size_t i = 0; i < held.size() && i < 12; i++) s.held += std::to_string(held[i]) + (i < 11 ? " " : "");
	std::sort(stood.begin(), stood.end());
	s.low  = stood[stood.size() / 20];
	s.high = stood[stood.size() - 1 - stood.size() / 20];
	return s;
}

struct Row {
	uint32_t display_hz, vblank_hz;
	double   fps;
	int      rate;   // the title's flip rate
	double   varies; // so much of the frame's time, up and down
	const char* what;

	// ... and where a picture for every refresh is there, or nearly, though the game is not regular: 95 frames for 120 refreshes.
	[[nodiscard]] bool Full() const { return fps > 0.75 * display_hz && fps < display_hz; }
	// Its flips come at the same distance every time: the frames all take the same, or all wait for the title's own cap.
	[[nodiscard]] bool Regular() const { return varies == 0 || fps * (1 - varies) > static_cast<double>(vblank_hz) / (rate + 1); }
};
Seen Play(const Row& row, const Choice& choice, bool vrr, bool newest, const PaceSettings& pace = {}, double latency = 0.0055) {
	Begin(row.what, static_cast<int>(row.fps), choice);
	g.latency       = latency;
	g.screen.newest = newest;
	Side         side(pace);
	std::mt19937 random(5);
	// (so few that a held game is not let go to see within them, which it is after 10 s at the earliest: GameHeldAtHalf)
	Game         game {.interval = [&](int) { return (1 + row.varies * (static_cast<double>(random() % 2001) / 1000 - 1)) / row.fps; }, .frames = 560, .rate = row.rate};
	if (vrr) {
		PlayVrr(side, game, row.vblank_hz, row.display_hz);
	} else {
		PlayFixed(side, game, {.vblank_hz = row.vblank_hz, .display_hz = row.display_hz});
	}
	side.Clear();
	return Look(game.began);
}

constexpr Row kRows[] = {
    {60, 60, 40, 1, 0.1, "60 Hz, 30 fps mode"},          {60, 60, 70, 0, 0.1, "60 Hz, 60 fps mode"},
    {60, 60, 52, 0, 0, "60 Hz, 60 mode at 52"},          {60, 60, 52, 0, 0.15, "60 Hz, 60 mode 45-61"},
    {60, 60, 31.6, 0, 0.05, "60 Hz, 31.6 uncapped"},     {120, 60, 40, 1, 0.1, "120 Hz, 30 fps mode"},
    {120, 60, 31.6, 0, 0.05, "120 Hz, 31.6 uncapped"},   {120, 60, 70, 0, 0.1, "120 Hz, 60 fps mode"},
    {120, 60, 52, 0, 0, "120 Hz, 60 mode at 52"},        {120, 60, 52, 0, 0.15, "120 Hz, 60 mode 45-61"},
    {120, 120, 45, 2, 0.1, "120 Hz out, 40 fps mode"},   {120, 120, 140, 0, 0.1, "120 Hz out, 120 mode"},
    {120, 120, 95, 0, 0.15, "120 Hz out, 120 at 95"},
    // (rates set by hand, where the title's vblank is the game's own rate; and a screen whose rate is no multiple of the vblank's)
    {60, 30, 40, 0, 0.1, "60 Hz, vblank at 30"},         {120, 40, 50, 0, 0.1, "120 Hz, vblank at 40"},
    {90, 60, 40, 1, 0.1, "90 Hz, 30 fps mode"},          {90, 60, 70, 0, 0.1, "90 Hz, 60 fps mode"},
    {144, 60, 40, 1, 0.1, "144 Hz, 30 fps mode"},        {144, 60, 70, 0, 0.1, "144 Hz, 60 fps mode"},
};
struct Way {
	const char* name;
	Choice      choice;
} constexpr kWays[] = {{"plain", {}}, {"FSR 3 2x", {Maker::Fsr3}}, {"MAKO 2x", {Maker::Mako}}, {"FSR 3 dyn", {Maker::Fsr3, true}}, {"MAKO dyn", {Maker::Mako, true}}};

void Print(const Row& row, const char* way, const char* mode, const Seen& s) {
	std::printf("%-24s %-9s %-13s %5.1f pictures, %5.1f frames; %5.1f-%5.1f ms, off %4.1f%s %s\n", row.what, way, mode, s.pictures, s.frames, s.low * 1e3, s.high * 1e3,
	            s.off * 1e3, s.held.empty() ? "" : s.steady ? "; steady" : "; UNSTEADY", s.held.c_str());
}

void Parity() {
	const bool print = std::getenv("TABLE") != nullptr;
	for (const Row& row: kRows) {
		for (const Way& way: kWays) {
			bool all_even = true;
			for (const bool newest: {true, false}) {
				const Seen vrr = Play(row, way.choice, true, newest), fixed = Play(row, way.choice, false, newest);
				if (print) Print(row, way.name, newest ? "VRR mailbox" : "VRR FIFO", vrr);
				if (print) Print(row, way.name, newest ? "fixed mailbox" : "fixed FIFO", fixed);
				all_even &= fixed.high - fixed.low < vrr.high - vrr.low + 1.0 / row.display_hz + 1e-4 && ((!row.Regular() && !(row.Full() && way.choice.maker != Maker::None && !way.choice.dynamic)) || fixed.steady);
				if (way.choice.maker != Maker::None && !way.choice.dynamic) { // the game's own frames are all there, and it has not become slower
					const Seen plain = Play(row, {}, false, newest), plain_vrr = Play(row, {}, true, newest);
					// (but for the hold at half of what the display takes)
					const double half = 0.5 * row.display_hz;
					CHECK(fixed.frames > 0.985 * std::min(plain.frames, half) && vrr.frames > 0.985 * std::min(plain_vrr.frames, half));
					// nor more uneven (a game that is held has its frames ready before: their place in its time says nothing)
					CHECK(fixed.frames < 0.99 * plain.frames || fixed.off < std::max(plain.off, 0.25 / row.display_hz) + 0.0007);
					CHECK(vrr.frames < 0.99 * plain_vrr.frames || vrr.off < plain_vrr.off + 0.0035);
				}
			}
			if (!all_even) std::printf("%s, %s: not even\n", row.what, way.name);
			CHECK(all_even);
		}
	}
}

// ---- The title's vblank is a timer of its own beside the display's: 60.00 a second on a screen of 59.94. What slips, and how often, in a minute ----
struct Slips {
	int pictures = 0, odd = 0; // not held as long as they should be
};
Slips Drift(const Choice& choice, uint32_t display_hz, double tick_hz, double screen_hz, bool lead_known, bool newest, int stands) {
	Begin("Drift", static_cast<int>(display_hz), choice);
	g.latency = 0.0055;
	Side         side;
	const double refresh = 1 / screen_hz;
	g.screen             = {.refresh = refresh, .phase = g.now + 0.75 * refresh, .newest = newest};
	Game game {.interval = [](int) { return 0.025; }, .frames = 1800, .rate = 1};
	PlayFixed(side, game, {.vblank_hz = 60, .display_hz = display_hz, .off = 1 / tick_hz - 1.0 / 60, .lead_known = lead_known});
	side.Clear();
	Slips  s;
	double before = 0;
	for (size_t i = 0; i + 1 < g.handed.size(); i++) {
		const double t = g.screen.Shows(g.handed[i].ready, before);
		if (newest && g.screen.Shows(g.handed[i + 1].ready, before) <= t + 1e-6) continue;
		if (i > 300) {
			s.pictures++;
			s.odd += std::lround((t - before) / refresh) != stands ? 1 : 0;
		}
		before = t;
	}
	return s;
}
void Drifts() {
	for (const bool newest: {true, false}) {
		for (const uint32_t hz: {60u, 120u}) {
			const double screen = hz / 1.001;
			const int    one    = static_cast<int>(hz / 60);
			for (const auto& [name, choice, stands]: {std::tuple {"plain", Choice {}, 2 * one}, {"FSR 3 2x", Choice {Maker::Fsr3}, one}}) {
				const Slips free = Drift(choice, hz, 60, screen, true, newest, stands), blind = Drift(choice, hz, 60, screen, false, newest, stands),
				            led = Drift(choice, hz, 60 / 1.001, screen, true, newest, stands);
				if (std::getenv("TABLE") != nullptr) {
					std::printf("%u Hz, 30 fps, %-8s %s: a minute of a timer at 60.00: %d of %d pictures held too long or short, %d of %d without knowing the display's "
					            "vblank; a timer that follows the display: %d of %d\n",
					            hz, name, newest ? "mailbox" : "FIFO", free.odd, free.pictures, blind.odd, blind.pictures, led.odd, led.pictures);
				}
				CHECK(led.odd == 0 && free.odd <= 12);
			}
		}
	}
}

// ---- What a real picture costs: a game that comes to need no generated ones is shown as soon as without frame generation ----
void NothingWaitsForNothing() {
	for (const Way& way: kWays) {
		for (const bool vrr: {true, false}) {
			const auto late = [&](const Choice& choice) { // from the end of a frame to the screen, the mean of the last hundred
				Begin("NothingWaitsForNothing", 0, choice);
				g.latency       = 0.0055;
				g.screen.newest = true;
				Side side({.hold = false}); // (2x holds a game of 60, and every second picture is a generated one: HeldAtHalf)
				Game game {.interval = [](int i) { return i < 200 ? 1.0 / 30 : 1.0 / 62; }, .frames = 700};
				if (vrr) {
					PlayVrr(side, game, 60, 60);
				} else {
					PlayFixed(side, game, {});
				}
				side.Clear();
				double sum = 0, before = 0;
				int    n = 0;
				for (size_t i = 0; i < g.handed.size(); i++) {
					const auto& h = g.handed[i];
					if (i + 1 < g.handed.size() && g.screen.Shows(g.handed[i + 1].ready, before) <= g.screen.Shows(h.ready, before) + 1e-6) continue; // (a newer one is there)
					before = g.screen.Shows(h.ready, before);
					if (h.generated || i + 100 < g.handed.size()) continue;
					sum += before - game.began[static_cast<size_t>(g.content.at(h.serial)) - 1];
					n++;
				}
				CHECK(n > 90);
				return sum / n;
			};
			CHECK(late(way.choice) < late({}) + (way.choice.dynamic ? 0.0175 : 0.0015)); // (the dynamic cadence shows the game a vblank back)
		}
	}
}

// ---- A generated picture that takes the GPU longer than a refresh: everything goes out later, and as even ----
void SlowGenerator() {
	for (const Way& way: kWays) {
		for (const bool vrr: {true, false}) {
			const Seen s = Play({120, 120, 45, 2, 0.1, "SlowGenerator"}, way.choice, vrr, true, {}, 0.0115);
			CHECK(s.high - s.low < (vrr ? 0.001 : 1.0 / 120 + 0.0005) && s.steady && s.frames > 39.5);
			CHECK(way.choice.maker == Maker::None || s.pictures > (way.choice.dynamic ? 118 : 79));
		}
	}
}

// ---- Pictures that the generator refuses: none is shown twice in place of one, with VRR or without; and when the display has no room for a second one
// for a while, the generator starts over afterwards ----
void RefusedAndResting() {
	for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
		for (const bool vrr: {true, false}) {
			Begin("RefusedAndResting", 0, {maker});
			g.latency       = 0.0055;
			g.refuse        = 20;
			g.screen.newest = true;
			Side side({.hold = false});
			Game game {.interval = [](int i) { return i / 200 == 1 ? 1.0 / 62 : 1.0 / 30; }, .frames = 600};
			if (vrr) {
				PlayVrr(side, game, 60, 60);
			} else {
				PlayFixed(side, game, {});
			}
			CHECK(g.repeated == 0 && g.room && g.shown_generated > 200);
			CHECK(maker != Maker::Fsr3 || g.restarts == 2); // (no room, room)
			side.Clear();
		}
	}
}

// ---- A display whose refreshes lie beside the title's vblanks: at 2x the pictures go out at the display's own refreshes. Without knowing when those are there is
// one picture for each of the title's vblanks at most, 60 a second. (The display's rate is never quite the round one, so the two slide past each other.) ----
void BesideTheVblanks() {
	for (const double hz: {90.0, 89.91, 144.0, 143.86, 165.0}) {
		for (const double fps: {36.0, 40.0, 45.0, 52.0, 60.0}) {
			for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
				for (const bool newest: {true, false}) {
					const auto play = [&](bool known) {
						Begin("BesideTheVblanks", static_cast<int>(fps), {maker});
						g.latency = 0.0055;
						g.screen  = {.refresh = 1 / hz, .phase = g.now + 0.0031, .newest = newest};
						Side side;
						Game game {.interval = [&](int) { return 1 / fps; }, .frames = 700};
						PlayFixed(side, game, {.vblank_hz = 60, .display_hz = static_cast<uint32_t>(std::lround(hz)), .lead_known = known});
						side.Clear();
						return Look(game.began);
					};
					const Seen seen = play(true), before = play(false);
					if (std::getenv("TABLE") != nullptr) {
						std::printf("%.2f Hz, %.0f fps, %s: %5.1f pictures, %4.1f-%4.1f ms, off %.1f; without the display's vblanks %5.1f, %4.1f-%4.1f ms, off %.1f\n", hz, fps,
						            newest ? "mailbox" : "FIFO", seen.pictures, seen.low * 1e3, seen.high * 1e3, seen.off * 1e3, before.pictures, before.low * 1e3, before.high * 1e3, before.off * 1e3);
					}
					CHECK(seen.pictures > 0.96 * std::min(2 * fps, hz) && before.pictures < 61 && seen.frames > 0.96 * std::min(fps, hz / 2));
					CHECK(seen.high - seen.low < 1 / hz + 1e-4 && (fps > hz / 2 || seen.off < before.off + 0.0002)); // (a game that is held has its frames ready before)
				}
			}
		}
	}
}

// ---- A frame limit: gamescope shows fewer pictures than the display could. What is made beyond that waits in line, and the game's frames with it: a
// generated picture is made only where there is a place for it: at 2x the game is held for that, unless too few of its frames were left ----
void FrameLimit() {
	struct Limited {
		uint32_t limit;
		double   fps;
		bool     vrr, fixed; // whether there is a place at 2x without the hold (at a fixed rate one generated picture in five frames is worth making: slotPace.h)
		bool     dynamic;    // ... for a picture at each of 60 vblanks a second
	};
	for (const Limited& l: {Limited {60, 30, true, true, true}, {60, 37, false, true, true}, {60, 52, false, true, true}, {60, 70, false, false, true}, {40, 30, false, true, false},
	                        {40, 45, false, false, false}, {0, 52, true, true, true}, {30, 45, false, false, false}}) {
		for (const Way& way: kWays) {
			for (const bool vrr: {true, false}) for (const bool hold: {true, false}) {
				if (!hold && l.limit == 30) continue; // (without the hold the pictures made before it pauses stay in line, as the game fills the limit)
				const auto play = [&](bool known, uint32_t display_hz, uint32_t limit) { // how long a picture waits for its turn on the screen, the longest of the last 300
					Begin("FrameLimit", static_cast<int>(l.fps), way.choice);
					g.latency        = 0.0055;
					g_told_of_limits = known;
					Side side({.hold = hold});
					Game game {.interval = [&](int) { return 1 / l.fps; }, .frames = 600};
					if (vrr) {
						PlayVrr(side, game, 60, display_hz, limit);
					} else {
						PlayFixed(side, game, {.vblank_hz = 60, .display_hz = display_hz, .limit = limit});
					}
					double waited = 0;
					for (size_t i = g.handed.size() - 300; i < g.handed.size(); i++) waited = std::max(waited, g.handed[i].shown - g.handed[i].ready);
					side.Clear();
					g_told_of_limits = true;
					return waited;
				};
				const double waited = play(true, 120, l.limit);
				const bool   room   = g.room;
				if (std::getenv("TABLE") != nullptr) std::printf("limit %u, %.0f fps, %s, %s: waits %.1f ms, room %d\n", l.limit, l.fps, way.name, vrr ? "VRR" : "fixed", waited * 1e3, room);
				if (way.choice.maker != Maker::None) CHECK(room == (way.choice.dynamic ? l.dynamic : hold ? l.limit == 0 || l.fps < l.limit / 1.2 : vrr ? l.vrr : l.fixed));
				if (l.limit == 0) continue;
				const double not_told = play(false, 120, l.limit);
				if (std::getenv("TABLE") != nullptr) std::printf("  without knowing of the limit %.1f ms\n", not_told * 1e3);
				CHECK(waited < not_told + 0.001);
				if (vrr) CHECK(waited < 0.6 / l.limit && (room || not_told > waited + 0.01));
			}
		}
	}
	// With the hold. A game that reaches the display's rate by itself keeps all its frames, and none are generated. One that does not has as many of its own as
	// generated ones, one of each in turn, and at most half of what the display takes.
	for (const uint32_t display_hz: {60u, 90u, 120u, 144u}) {
		for (const uint32_t limit: {0u, 40u, 48u, 60u, 72u}) {
			if (limit > display_hz) continue;
			for (const double fps: {25.0, 40.0, 58.0, 75.0}) {
				for (const Maker maker: {Maker::Fsr3, Maker::Mako}) {
					for (const bool vrr: {true, false}) {
						const double takes = Libs::VideoOut::Vrr::PictureHz(display_hz, limit, vrr), own = std::min(fps, 60.0);
						if (takes > 1.08 * own && takes < 1.3 * own) continue; // (at the edge between the two)
						const bool full = takes < 1.2 * own;
						Begin("HeldAtHalf", static_cast<int>(fps), {maker});
						g.latency       = 0.0055;
						g.screen.newest = false;
						Side side;
						Game game {.interval = [&](int) { return 1 / fps; }, .frames = 700};
						if (vrr) {
							PlayVrr(side, game, 60, display_hz, limit);
						} else {
							PlayFixed(side, game, {.vblank_hz = 60, .display_hz = display_hz, .limit = limit});
						}
						const double real = std::min(own, full ? takes : 0.5 * takes);
						const Seen   s    = Look(game.began);
						if (std::getenv("TABLE") != nullptr) {
							std::printf("%u Hz, limit %u, %.0f fps, %s: %.1f of the game's, %.1f shown, %.1f-%.1f ms, held %.1f\n", display_hz, limit, fps, vrr ? "VRR" : "fixed", s.frames, s.pictures, s.low * 1e3, s.high * 1e3, g.hold * 1e3);
						}
						CHECK(g.told == (full ? FrameGenHost::Room::Full : FrameGenHost::Room::There) && g.rooms == (full ? 1 : 0));
						CHECK(s.frames > 0.96 * real && s.frames < 1.02 * real);
						// (a limit on a fixed 144 Hz screen is 72 pictures, of which the title's 60 vblanks fill 60: DisplayVblank)
						const double most = !vrr && limit != 0 ? 59.0 : 1000.0;
						CHECK(full ? s.pictures < 1.02 * real && g.hold == 0 : s.pictures > std::min(1.93 * real, most));
						side.Clear();
					}
				}
			}
		}
	}
	// A game that comes to reach the limit gets all its frames back, though nobody sees how fast it could be while it is held; one that never does is let go
	// to see now and then, ever more rarely, or never where its frames plainly take too long.
	for (const bool vrr: {true, false}) {
		const auto play = [&](const std::function<double(int)>& interval, int frames) {
			Begin("ReachesTheLimit", vrr ? 1 : 0, {Maker::Fsr3});
			g.latency = 0.0055;
			Side side;
			Game game {.interval = interval, .frames = frames};
			if (vrr) {
				PlayVrr(side, game, 60, 60);
			} else {
				PlayFixed(side, game, {});
			}
			side.Clear();
			return std::pair {g.told, g.rooms};
		};
		const auto fast = [](int i) { return i < 1200 ? 1.0 / 40 : 1.0 / 70; };
		CHECK(play(fast, 2000) == (std::pair {FrameGenHost::Room::Full, 1}));
		CHECK(play([](int i) { return i < 700 ? 1.0 / 70 : 1.0 / 40; }, 1400) == (std::pair {FrameGenHost::Room::There, 2}));
		CHECK(play([](int) { return 1.0 / 40; }, 4000).second == 0);                                  // 25 ms: it is never let go
		CHECK(play([](int) { return 1.0 / 48; }, 6000).second == 0); // 21 ms, for more than three minutes: let go to see now and then, and nobody is told
		CHECK(g.holds >= 5 && g.holds <= 13);
		CHECK(play([](int i) { return i % 2 == 0 ? 1.0 / 62 : 1.0 / 48; }, 6000).second <= 2);     // near the edge
	}
	// Kyty's menu pauses the game, which reaches the limit then: the row goes on saying how it runs in play (I123). What was so before the menu stays, and a game
	// that reaches the limit in play as well is said to, a little later.
	for (const bool vrr: {true, false}) {
		for (const bool hold: {true, false}) {
			Begin("InTheMenu", (vrr ? 1 : 0) + (hold ? 2 : 0), {Maker::Fsr3});
			g.latency = 0.0055;
			Side       side({.hold = hold});
			const auto play = [&](bool menu, double fps, int frames) { // what is told at the end, and how often that changed
				const int before = g.rooms;
				g.menu           = menu;
				Game game {.interval = [fps](int) { return 1 / fps; }, .frames = frames};
				if (vrr) {
					PlayVrr(side, game, 60, 60);
				} else {
					PlayFixed(side, game, {});
				}
				return std::pair {g.told, g.rooms - before};
			};
			using Told      = FrameGenHost::Room;
			const double in_play = hold ? 40 : 25; // (without the hold 2x wants twice its rate to fit)
			CHECK(play(false, in_play, 200) == (std::pair {Told::There, 0}));
			CHECK(play(true, 70, 1500) == (std::pair {Told::There, 0}));
			CHECK(play(false, in_play, 400) == (std::pair {Told::There, 0}));
			CHECK(play(true, 70, 1500) == (std::pair {Told::There, 0}));
			CHECK(play(false, 70, 600) == (std::pair {Told::Full, 1}));
			CHECK(play(true, 70, 600) == (std::pair {Told::Full, 0})); // (as in play)
			CHECK(play(false, in_play, 1500) == (std::pair {Told::There, 1}));
			g.menu = false;
			side.Clear();
		}
	}
	// What makes no pictures is not held: a menu, a film. And it is again when they are back.
	for (const bool vrr: {true, false}) {
		Begin("HeldAtHalf", 1, {Maker::Fsr3});
		g.latency = 0.0055;
		Side       side;
		const auto play = [&](int refuse) {
			g.refuse = refuse;
			Game         game {.interval = [](int) { return 1.0 / 42; }, .frames = 200};
			const double from = g.now;
			if (vrr) {
				PlayVrr(side, game, 60, 60);
			} else {
				PlayFixed(side, game, {});
			}
			return 200 / (g.now - from);
		};
		CHECK(play(0) < 31.5);
		CHECK(play(100) > 34 && g.hold == 0); // (after a second)
		CHECK(play(0) < 31.5 && g.hold > 0);
		g.Allow({}); // paused, for memory say
		CHECK(play(0) > 39 && g.hold == 0);
		side.Clear();
	}
	// The limit goes, and comes back.
	for (const Choice& choice: {Choice {Maker::Fsr3}, Choice {Maker::Fsr3, true}}) {
		Begin("FrameLimit", 0, choice);
		g.latency = 0.0055;
		Side side;
		const uint32_t low = choice.dynamic ? 40 : 30;
		for (const uint32_t limit: {low, 0u, low}) {
			Game game {.interval = [](int) { return 1.0 / 30; }, .frames = 200};
			const int before = g.shown_generated, finished = g.finished;
			PlayVrr(side, game, 60, 120, limit);
			if (!choice.dynamic) CHECK(std::abs((g.finished - finished) - (g.shown_generated - before)) <= 2); // (each one that was shown, for the overlay's times)
			CHECK(g.room == (limit == 0) && (g.shown_generated - before > 150) == (limit == 0) && (choice.dynamic || limit == 0 || g.told == FrameGenHost::Room::Full)); // (30 frames of 30 at 2x)
		}
		const int told = g.rooms;
		Game      again {.interval = [](int) { return 1.0 / 30; }, .frames = 60};
		PlayVrr(side, again, 60, 120, 35 - (choice.dynamic ? 0 : 8));
		CHECK(!g.room && g.rooms > told); // another one that is too low is told anew: the player reads its number
		g.Allow({});
		Game game {.interval = [](int) { return 1.0 / 30; }, .frames = 20};
		PlayVrr(side, game, 60, 120, low);
		CHECK(g.room && g.hold == 0); // (of nothing that runs)
		side.Clear();
	}
}

// ---- The dynamic cadence stops where the display takes fewer pictures than the title has vblanks. Not for a vblank that comes early, as the first one may
// after those that followed the game's flips, and no longer than it is so ----
void RoomForEveryVblank() {
	Begin("RoomForEveryVblank", 0, {Maker::Fsr3, true});
	g.latency = 0.0055;
	Side       side;
	const auto play = [&](double vblank, double shortest, double first, int vblanks) { // the game: 30 frames a second
		g.vblank         = vblank;
		const int before = g.shown_generated;
		double    flip   = g.now;
		for (int i = 0; i < vblanks; i++) {
			if (g.now >= flip - 1e-9) {
				side.Flip(side.NewFrame());
				flip += 1.0 / 30;
			}
			const double next = g.now + (i == 0 ? first : vblank);
			(void)side.framegen.Vblank();
			for (double in = side.framegen.PendingIn(shortest); g.now + in < next; in = side.framegen.PendingIn(shortest)) {
				g.now += std::max(in, 0.0);
				(void)side.framegen.ShowPending();
			}
			g.now = std::max(g.now, next);
			if (i == 0) side.Flip(side.NewFrame()); // (while only the early one is known)
		}
		return g.shown_generated - before;
	};
	constexpr double k120 = 1.0 / 120, k60 = 1.0 / 60;
	CHECK(play(k120, k120, 0.003, 240) > 60 && g.room && g.rooms == 0);
	CHECK(play(k120, k60, k120, 240) < 10 && !g.room && g.rooms == 1); // (a frame limit of 60)
	CHECK(play(k60, k60, k60, 120) > 30 && g.room);                    // the title goes to 60 vblanks under it
	side.Clear();
}

// ---- KYTY_DISPLAY_PACE=0: every picture goes out when it did before Kyty knew of the limit, and of a display's refreshes beside the title's vblanks ----
void NotByTheDisplay() {
	for (const Way& way: kWays) {
		for (const bool vrr: {true, false}) {
			for (const uint32_t display_hz: {60u, 90u, 120u, 144u}) {
				for (const uint32_t limit: {0u, 30u, 60u}) {
					const auto play = [&](bool by_display, bool knows) {
						Begin("NotByTheDisplay", static_cast<int>(display_hz), way.choice);
						g.latency        = 0.0055;
						g_by_display     = by_display;
						g_told_of_limits = knows;
						Side side({.hold = false}); // (as it was then)
						Game game {.interval = [](int i) { return i % 3 == 0 ? 0.017 : 0.0215; }, .frames = 400};
						if (vrr) {
							PlayVrr(side, game, 60, display_hz, limit);
						} else {
							PlayFixed(side, game, {.vblank_hz = 60, .display_hz = display_hz, .lead_known = knows || display_hz % 60 == 0, .limit = limit});
						}
						side.Clear();
						g_by_display = g_told_of_limits = true;
						std::vector<double> at;
						for (const auto& h: g.handed) at.push_back(h.ready);
						return at;
					};
					const auto former = play(true, false), off = play(false, true), on = play(true, true);
					CHECK(off == former && off.size() > 300);
					// With it a game is timed the same where there is nothing to know.
					if (limit == 0 && (vrr || display_hz % 60 == 0)) CHECK(on == former);
					if (vrr && limit == 30) CHECK(on != former);
				}
			}
		}
	}
}

// ---- HDR beside SDR: the same rows, though drawing an HDR frame takes the present thread a millisecond more ----
void HdrIsAsEven() {
	for (const Row& row: kRows) {
		for (const Way& way: kWays) {
			for (const bool vrr: {true, false}) {
				const auto play = [&](uint32_t flags) {
					Begin(row.what, static_cast<int>(row.fps), way.choice);
					g.latency        = 0.0055;
					g.screen.newest  = true;
					g.drawing_hdr    = 0.0016;
					g.hdr            = flags != 0;
					Side side;
					side.flags = flags;
					std::mt19937 random(5);
					Game game {.interval = [&](int) { return (1 + row.varies * (static_cast<double>(random() % 2001) / 1000 - 1)) / row.fps; }, .frames = 500, .rate = row.rate};
					if (vrr) {
						PlayVrr(side, game, row.vblank_hz, row.display_hz);
					} else {
						PlayFixed(side, game, {.vblank_hz = row.vblank_hz, .display_hz = row.display_hz});
					}
					side.Clear();
					return Look(game.began);
				};
				const Seen sdr = play(0), hdr = play(4);
				CHECK(std::abs(hdr.low - sdr.low) < 0.0011 && std::abs(hdr.high - sdr.high) < 0.0016 && std::abs(hdr.frames - sdr.frames) < 0.5 && std::abs(hdr.off - sdr.off) < 0.0005);
			}
		}
	}
}

// ---- The game goes from SDR to HDR and back while it is played: the swapchain is made anew, 0.15 s. No frame of either kind goes into a picture with
// one of the other, every frame is shown or given back, and the pacing is what it was within a few frames ----
void HdrChangesInPlay() {
	for (const Way& way: kWays) {
		for (const bool vrr: {true, false}) {
			for (const bool ahead: {true, false}) {
				Begin("HdrChangesInPlay", 0, way.choice);
				g.latency       = 0.0055;
				g.screen.newest = true;
				g.drawing_hdr   = 0.0016;
				Side side({.draw_ahead = ahead});
				Game game {.interval = [&](int i) {
					           side.flags = i / 200 % 2 == 1 ? 4 : 0;
					           return 0.025;
				           },
				           .frames = 800, .rate = 1};
				if (vrr) {
					PlayVrr(side, game, 60, 120);
				} else {
					PlayFixed(side, game, {.vblank_hz = 60, .display_hz = 120});
				}
				side.Clear();
				CHECK(g.free.size() == g.frames.size() && g.mixed == 0);
				// Of the pictures from half a second after each change on, how long each stood.
				const double nominal = way.choice.maker == Maker::None ? 1.0 / 30 : 1.0 / 60;
				double       since = 0, before = 0, last = 0;
				bool         kind = false;
				int          odd = 0;
				for (const auto& h: g.handed) {
					const double t = g.screen.Shows(h.ready, before);
					if (h.hdr != kind) since = t;
					kind = h.hdr;
					if (since > 0 && t > since + 0.5 && std::abs(t - last - nominal) > 0.0015) odd++;
					last = before = t;
				}
				CHECK(since > 0 && odd <= 3); // (a refresh that the pacing gives back after the disturbance, once)
			}
		}
	}
}
} // namespace

int main() {
	Picture::MonoSetSource([] { return g.now; });
	std::freopen("/dev/null", "w", stderr);
	Parity();
	Drifts();
	NothingWaitsForNothing();
	SlowGenerator();
	RefusedAndResting();
	BesideTheVblanks();
	FrameLimit();
	RoomForEveryVblank();
	NotByTheDisplay();
	HdrIsAsEven();
	HdrChangesInPlay();
	std::printf("PresenterPaceTests: ok\n");
}
