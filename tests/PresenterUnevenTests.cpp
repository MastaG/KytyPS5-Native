// Games that drop frames, stutter and change their rate, on a scripted screen: what the pacing of frame generation does with them, beside the same game
// without frame generation and without pacing (KYTY_FRAMEGEN_PACE=0). Some play back the flip times of real games (tests/data/flips). TABLE=1 prints it.
#include "presenterWorld.h"

#include <filesystem>
#include <fstream>

namespace {
using Intervals = std::vector<double>; // from one frame of the game to the next, in milliseconds

Intervals Even(double ms, int frames) {
	return Intervals(static_cast<size_t>(frames), ms);
}
Intervals With(Intervals v, std::initializer_list<std::pair<int, double>> odd) {
	for (const auto& [i, ms]: odd) v[static_cast<size_t>(i)] = ms;
	return v;
}
Intervals Steps(std::initializer_list<double> rates) { // two seconds of each
	Intervals v;
	for (const double fps: rates) v.insert(v.end(), static_cast<size_t>(2 * fps), 1000 / fps);
	return v;
}
Intervals Jitter(double ms, double by, int frames) { // flips early and late about an even rate, not one after the other
	std::mt19937 random(3);
	Intervals    v;
	double       before = 0;
	for (int i = 0; i < frames; i++) {
		const double now = by * (static_cast<double>(random() % 2001) / 1000 - 1);
		v.push_back(ms + now - before);
		before = now;
	}
	return v;
}
Intervals Hover(double low, double high, int frames) {
	Intervals v;
	for (int i = 0; i < frames; i++) v.push_back(1000 / ((low + high) / 2 + (high - low) / 2 * std::sin(i / 25.0)));
	return v;
}
Intervals Alternating(double a, double b, int frames) {
	Intervals v;
	for (int i = 0; i < frames; i++) v.push_back(i % 2 == 0 ? a : b);
	return v;
}

struct Case {
	std::string name;
	uint32_t    vblank_hz; // the title's: 60, or 120 for one that has the 120 Hz output
	Intervals   game;
	int         rate = 0; // of its flips: a game that caps itself makes its frames a little faster and waits
	double      changes = 0; // half of what its interval changes by, in ms: a real frame waits half an interval, so that much more or less
};
std::vector<Case> Cases() {
	std::vector<Case> c;
	for (const auto& [name, hz, ms]: {std::tuple {"30", 60u, 1000 / 30.0}, {"40", 120u, 25.0}, {"60", 60u, 1000 / 60.0}}) {
		const std::string at = std::string(" at ") + name;
		const Intervals   even = Even(0.9 * ms, 300);
		const int         rate = static_cast<int>(std::lround(ms * hz / 1000)) - 1;
		c.push_back({"even" + at, hz, even, rate});
		c.push_back({"one dropped" + at, hz, With(even, {{150, 1.9 * ms}}), rate});
		c.push_back({"two dropped" + at, hz, With(even, {{150, 1.9 * ms}, {151, 1.9 * ms}}), rate});
		Intervals every = even;
		for (size_t i = 60; i < every.size(); i += static_cast<size_t>(1000 / ms)) every[i] = 1.9 * ms;
		c.push_back({"one a second" + at, hz, every, rate});
		c.push_back({"stutters" + at, hz, With(even, {{80, 50 + ms}, {150, 100 + ms}, {220, 400 + ms}}), rate});
		c.push_back({"jitter 4 ms" + at, hz, Jitter(0.95 * ms, 4, 300), rate});
		c.push_back({"free, jitter 1 ms" + at, hz, Jitter(ms, 1, 300)});
		c.push_back({"free, jitter 4 ms" + at, hz, Jitter(ms, 4, 300)});
	}
	c.push_back({"60 to 45 and back", 60, Steps({60, 45, 60}), 0, 2.8});
	c.push_back({"40 to 32 and back", 120, Steps({40, 32, 40}), 0, 3.1});
	c.push_back({"30 to 24 and back", 60, Steps({30, 24, 30}), 0, 4.2});
	c.push_back({"58 to 62", 60, Hover(58, 62, 400)});
	c.push_back({"38 to 42", 120, Hover(38, 42, 300)});
	c.push_back({"25 and 41 ms", 60, Alternating(25, 41, 300)});
#ifdef KYTY_FLIP_DATA
	std::vector<std::filesystem::path> files;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_FLIP_DATA)) files.push_back(e.path());
	std::ranges::sort(files);
	for (const auto& file: files) { // "<title id>-<what>-<vblanks>.txt": intervals in milliseconds
		std::ifstream in(file);
		Intervals     v;
		for (double ms = 0; in >> ms;) v.push_back(ms);
		CHECK(v.size() > 200);
		const std::string stem = file.stem();
		c.push_back({stem, static_cast<uint32_t>(std::stoi(stem.substr(stem.rfind('-') + 1))), v});
	}
#endif
	return c;
}

struct Way {
	const char* name;
	Choice      choice;
} constexpr kWays[] = {{"plain", {}}, {"FSR 3 2x", {Maker::Fsr3}}, {"MAKO 2x", {Maker::Mako}}, {"FSR 3 dyn", {Maker::Fsr3, true}}, {"MAKO dyn", {Maker::Mako, true}}};

struct Played {
	std::vector<double> frame;      // when each of the game's frames came on the screen; 0: never
	std::vector<double> late;       // ... and how long after its flip
	std::vector<double> stood;      // how long each picture stood
	std::vector<double> at;         // from when
	std::vector<std::pair<double, double>> delays; // of each picture: when it came on the screen, and how long after its place in the game's time
	std::vector<double> gap;       // from the flip before to that of each frame
	int                 rooms = 0; // how often generating ended or began for want of refreshes
	int                 generated = 0, back = 0; // pictures that show an earlier moment than the one before
	double              off       = 0; // how far a picture's time on the screen is from its place in the game's time, the mean
};
Played Play(const Case& c, const Choice& choice, const PaceSettings& pace, bool vrr, uint32_t display_hz) {
	Begin(c.name.c_str(), static_cast<int>(display_hz), choice);
	g.latency       = 0.0055;
	g.screen.newest = true;
	Side side(pace);
	Game game {.interval = [&](int i) { return c.game[std::min(static_cast<size_t>(i), c.game.size() - 1)] * 1e-3; }, .frames = static_cast<int>(c.game.size()), .rate = c.rate, .buffers = c.rate > 0 ? size_t {1} : size_t {2}};
	if (vrr) {
		PlayVrr(side, game, c.vblank_hz, display_hz);
	} else {
		PlayFixed(side, game, {.vblank_hz = c.vblank_hz, .display_hz = display_hz});
	}
	side.Clear();
	Played p;
	p.rooms = g.rooms;
	for (size_t i = 0; i < c.game.size(); i++) p.gap.push_back(i > 0 ? g.taken.at(i + 1) - g.taken.at(i) : 0);
	p.frame.resize(c.game.size() + 2);
	p.late.resize(c.game.size() + 2);
	double before = 0, content_before = -1, mean = 0;
	std::vector<double> delay;
	for (size_t i = 0; i < g.handed.size(); i++) {
		const auto&  h = g.handed[i];
		const double t = g.screen.Shows(h.ready, before);
		if (i + 1 < g.handed.size() && g.screen.Shows(g.handed[i + 1].ready, before) <= t + 1e-6) continue; // a newer one is there by then
		const double content = g.content.at(h.serial) - 1;
		const size_t from    = static_cast<size_t>(std::max(std::floor(content), 0.0));
		p.back += content <= content_before ? 1 : 0;
		content_before = content;
		if (before > 0) p.stood.push_back(t - before);
		p.at.push_back(t);
		before = t;
		if (h.generated) {
			p.generated++;
		} else {
			p.frame[from] = t;
			p.late[from]  = t - g.taken.at(from + 1);
		}
		delay.push_back(t - (game.began[from] + (content - static_cast<double>(from)) * (game.began[from + 1] - game.began[from])));
		mean += delay.back();
		p.delays.emplace_back(t, delay.back());
	}
	mean /= static_cast<double>(delay.size());
	for (const double d: delay) p.off += std::abs(d - mean) / static_cast<double>(delay.size());
	return p;
}

double Usual(const Intervals& v, size_t at) { // of the nine before
	const size_t        from = at > 9 ? at - 9 : 0;
	std::vector<double> last(v.begin() + static_cast<std::ptrdiff_t>(from), v.begin() + static_cast<std::ptrdiff_t>(std::max(at, from + 1)));
	std::ranges::sort(last);
	return last[last.size() * 3 / 4];
}

void Uneven() {
	const bool print  = std::getenv("TABLE") != nullptr;
	int        faults = 0;
	for (const Case& c: Cases()) {
		for (const uint32_t hz: {60u, 120u}) {
			if (c.vblank_hz > hz) continue;
			for (const bool vrr: {true, false}) {
				const Played plain = Play(c, {}, {}, vrr, hz);
				for (const Way& way: kWays) {
					if (way.choice.maker == Maker::None) continue;
					// (The pacing by itself. A game that is held has a frame ready before its flip, and the place of a picture in the game's time says nothing then.)
					const Played p = Play(c, way.choice, {.hold = false}, vrr, hz), old = Play(c, way.choice, {.mode = PaceMode::Off}, vrr, hz);
					double       most = 0, sum = 0, over = 0, late = 0; // over: past what is allowed; late: the longest wait of a late frame
					int          n = 0, missing = 0;
					const double refresh = 1.0 / hz, step = vrr && !way.choice.dynamic ? refresh : 1.0 / c.vblank_hz;
					const double base = vrr ? 0.0068 : 0.0098 + 0.8 * refresh; // the GPU's work and, at a fixed rate, from the flip's vblank to the display's
					// (The start is not judged. At the dynamic cadence that is a frame more: the sixth is shown while the latency is still being learnt, where
					// KYTY_FRAMEGEN_DYNAMIC_REAL=0 has a generated picture as late in its place.)
					for (size_t i = way.choice.dynamic ? 6 : 5; i + 5 < c.game.size(); i++) {
						if (plain.frame[i] == 0) continue;
						if (p.frame[i] == 0) {
							missing++;
							continue;
						}
						const double usual = std::max(Usual(p.gap, i), std::min({p.gap[i - 2], p.gap[i - 1], p.gap[i]}));
						// The third longest of the last eight: so long the pacing remembers a slower stretch, but not one frame or two. (The dynamic cadence's
						// latency looks back over 16 frames and then has to be given back.)
						const size_t back = way.choice.dynamic ? 24 : 8;
						std::vector<double> last(p.gap.begin() + static_cast<std::ptrdiff_t>(i > back ? i - back : 1), p.gap.begin() + static_cast<std::ptrdiff_t>(i + 1));
						std::ranges::sort(last, std::greater {});
						const double now = std::max(usual, last[2]);
						sum += p.late[i];
						most = std::max(most, p.late[i]);
						const double may = way.choice.dynamic ? now + step : 0.5 * now + step;
						over = std::max(over, p.late[i] - (may + base)); // half the game's interval and a refresh, the title's vblank at a fixed rate; the dynamic cadence: a whole one and a vblank
						if (p.gap[i] > 1.45 * usual + (vrr && !way.choice.dynamic ? 0.0005 : 1.05 / c.vblank_hz)) late = std::max(late, p.late[i]);
						n++;
					}
					std::string fault;
					if (p.back != 0) fault += " BACKWARDS";
					if (missing > 3 && !way.choice.dynamic) fault += " FRAMES MISSING"; // (the dynamic cadence may show a picture near one in its place; one goes when generating ends, one when the queue has to catch up)
					if (over > 0) fault += " WAITS";
					if (!way.choice.dynamic) { // held: every frame is there, in its order, and the display gets as many pictures as from the plain game, or it is full
						const Played held  = Play(c, way.choice, {}, vrr, hz);
						const auto   lost  = std::count(held.frame.begin(), held.frame.begin() + static_cast<std::ptrdiff_t>(c.game.size()), 0.0);
						const double rate  = static_cast<double>(held.at.size()) / (held.at.back() - held.at.front()), before = static_cast<double>(plain.at.size()) / (plain.at.back() - plain.at.front());
						if (held.back != 0 || lost > 5) fault += " HELD BADLY";
						if (rate < 0.97 * std::min(before, static_cast<double>(hz))) fault += " HELD TOO LONG";
					}
					if (late > (way.choice.dynamic || !vrr ? step : 0.0117) + base && !(way.choice.dynamic && c.name.starts_with("PPSA"))) fault += " LATE HELD";
					const double allowed = 0.25 * refresh + 0.0007 + c.changes * 1e-3;
					const bool   as_fast = old.at.back() - old.at.front() < 1.03 * (p.at.back() - p.at.front()); // (unpaced it holds some games to half their rate)
					if ((as_fast && p.off > old.off + allowed) || (!way.choice.dynamic && p.off > plain.off + allowed)) fault += " UNEVEN";
					faults += fault.empty() ? 0 : 1;
					if (print || !fault.empty()) {
						std::printf("%-26s %3u Hz %-5s %-9s: waits %5.1f ms, at most %5.1f (late %4.1f), unpaced %5.1f; off %4.1f (plain %4.1f, unpaced %4.1f); missing %d, generated %d of %zu%s\n",
						            c.name.c_str(), hz, vrr ? "VRR" : "fixed", way.name, sum / n * 1e3, most * 1e3, late * 1e3, *std::ranges::max_element(old.late) * 1e3, p.off * 1e3,
						            plain.off * 1e3, old.off * 1e3, missing, p.generated, c.game.size(), fault.c_str());
					}
				}
			}
		}
	}
	CHECK(faults == 0);
}

// ---- A rate that changes for good: from the fifth frame after it on no less even than without pacing, and no frame waits longer than at that rate ----
void NewRateIsLearnt() {
	const bool print = std::getenv("TABLE") != nullptr;
	int        wrong = 0;
	for (const auto& [from, to, vblank_hz]: {std::tuple {30.0, 24.0, 60u}, {24.0, 30.0, 60u}, {60.0, 45.0, 60u}, {45.0, 60.0, 60u}, {40.0, 32.0, 120u}, {32.0, 40.0, 120u}, {30.0, 15.0, 60u}, {15.0, 30.0, 60u}}) {
		for (const uint32_t hz: {60u, 120u}) {
			if (vblank_hz > hz) continue;
			for (const bool vrr: {true, false}) {
				Intervals game = Even(1000 / from, 150);
				game.insert(game.end(), 60, 1000 / to);
				const Case c {"NewRateIsLearnt", vblank_hz, game};
				struct Judged {
					double off = 0, most = 0;
					bool   rests = false; // generating begins or ends for want of refreshes: once, everything is a refresh sooner or later from then on
				};
				const auto judge = [&](const Choice& choice, PaceMode mode) { // the frames 5 to 45 after the change
					const Played p = Play(c, choice, {.mode = mode, .hold = false}, vrr, hz); // (the pacing by itself, as in Uneven)
					Judged       j;
					double       mean = 0;
					int          n    = 0;
					j.rests           = p.rooms != 0;
					for (const auto& [t, delay]: p.delays) {
						if (t < p.frame[155] || t > p.frame[195]) continue;
						mean += delay;
						n++;
					}
					for (const auto& [t, delay]: p.delays) {
						if (t >= p.frame[155] && t <= p.frame[195]) j.off += std::abs(delay - mean / n) / n;
					}
					for (size_t i = 155; i < 195; i++) j.most = std::max(j.most, p.late[i]);
					return j;
				};
				const Judged plain = judge({}, PaceMode::Midway);
				for (const Way& way: kWays) {
					if (way.choice.maker == Maker::None) continue;
					const Judged paced = judge(way.choice, PaceMode::Midway), unpaced = judge(way.choice, PaceMode::Off);
					const double refresh = 1.0 / hz, interval = std::max(1 / to, 1.0 / vblank_hz), step = vrr && !way.choice.dynamic ? refresh : 1.0 / vblank_hz;
					const double may     = (way.choice.dynamic ? interval + step : 0.5 * interval + step) + (vrr ? 0.0068 : 0.0098 + 0.8 * refresh);
					const bool   ok      = paced.off < std::max({plain.off, unpaced.off, 0.25 * refresh}) + 0.0005 + (paced.rests ? 0.5 * refresh : 0) && paced.most < may;
					wrong += ok ? 0 : 1;
					if (print || !ok) {
						std::printf("%2.0f to %2.0f, %3u Hz %-5s %-9s: off %4.1f (plain %4.1f, unpaced %4.1f), longest wait %4.1f of %4.1f%s\n", from, to, hz, vrr ? "VRR" : "fixed", way.name,
						            paced.off * 1e3, plain.off * 1e3, unpaced.off * 1e3, paced.most * 1e3, may * 1e3, ok ? "" : " WRONG");
					}
				}
			}
		}
	}
	CHECK(wrong == 0);
}

// ---- After a dropped frame, or two, the row is what it was within three frames of the game's; how often the display repeats a picture says it ----
void RhythmComesBack() {
	for (const uint32_t hz: {60u, 120u}) {
		for (const bool vrr: {true, false}) {
			for (const Way& way: kWays) {
				for (const int dropped: {1, 2}) {
					Intervals game = Even(33.0, 300);
					for (int i = 0; i < dropped; i++) game[static_cast<size_t>(150 + i)] = 90.0; // (longer than the frame that waits beside it)
					const Played p = Play({"RhythmComesBack", 60, game, 1}, way.choice, {}, vrr, hz);
					const double nominal = way.choice.maker == Maker::None ? 1.0 / 30 : 1.0 / 60, from = p.frame[static_cast<size_t>(150 + dropped + 3)];
					CHECK(from > 0);
					int odd = 0;
					for (size_t i = 0; i < p.stood.size(); i++) {
						const double at = p.at[i + 1];
						if (at > from + 0.001 && at < from + 3 && std::abs(p.stood[i] - nominal) > 0.0012) odd++;
					}
					CHECK(odd <= (way.choice.maker == Maker::None ? 0 : 1)); // (one refresh that the pacing gives back later)
				}
			}
		}
	}
}
} // namespace

int main() {
	Picture::MonoSetSource([] { return g.now; });
	std::freopen("/dev/null", "w", stderr);
	NewRateIsLearnt();
	Uneven();
	RhythmComesBack();
	std::printf("PresenterUnevenTests: ok\n");
}
