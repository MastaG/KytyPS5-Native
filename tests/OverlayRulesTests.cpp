// What the performance overlay says (graphics/presentation/overlayRules.h), over recordings of real runs and over made-up series that once made it, or one of the designs
// before it, say something false. Each is judged four times a second for as long as it lasts, and what must never be said is looked for at every moment.
//   overlay_rules_tests           the tests
//   overlay_rules_tests -v        also what was said, and for how much of the time
//   overlay_rules_tests <file>    judges the series in a file (as tests/data/overlay-recordings.txt) and prints the lines
#include "graphics/presentation/overlayLayout.h"

#include "OverlaySeries.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <set>
#include <sstream>
#include <string>
#include <vector>

static std::atomic<uint64_t> g_asked {0}; // for memory
void* operator new(size_t size) {
	g_asked++;
	void* p = std::malloc(size);
	if (p == nullptr) std::abort();
	return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

int    g_failed = 0, g_cases = 0;
size_t g_moments = 0;
bool   g_tells   = false;

bool Has(const std::string& text, const char* part) {
	return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const char* part) {
	size_t n = 0;
	for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
		n++;
	}
	return n;
}

// What must be said at some moment, and what at none. "a|b": one of them.
using Words = std::vector<const char*>;
constexpr const char* ANY = "▲";

void Check(const Series& s, double end, const Words& must, const Words& never) {
	g_cases++;
	std::set<std::string>      wrong;
	std::map<std::string, int> said;
	std::string                all;
	std::optional<int>         last;
	double                     last_at = -1e9;
	bool                       had     = false;
	Replay(s, end, [&](const Judge& judge, double now) {
		g_moments++;
		const std::string two = LineText(judge, s.running, Level::Line), three = LineText(judge, s.running, Level::Panel);
		said[TroubleText(judge.Now()) + LimitText(judge.Limit(Level::Panel))]++;
		for (const auto& line: {two, three}) {
			for (const char* word: never) {
				if (Has(line, word)) wrong.insert(std::string("false: ") + word + " in \"" + line + "\"");
			}
			if (Count(line, ANY) > 1) wrong.insert("two signs: " + line);
			if (Has(line, "nan") || Has(line, "inf") || Has(line, "-")) wrong.insert("not a number: " + line);
			all += line + "\n";
		}
		const auto& trouble = judge.Now();
		if (Has(LineText(judge, s.running, Level::Fps), "limit") || Has(LineText(judge, s.running, Level::Fps), "·")) wrong.insert("more than rate and trouble on level 1");
		if (trouble && judge.Limit(Level::Panel) != RateLimit::None) wrong.insert("a limit beside a trouble: " + three);
		if (!s.machine.gpu && judge.Limit(Level::Full) != RateLimit::None) wrong.insert("a limit that nobody measured");
		if ((trouble.word == Word::Stops || trouble.word == Word::Hitches) && trouble.count < 2) wrong.insert("several that are one");
		if (trouble.word == Word::Hitch && trouble.ms < 100) wrong.insert("a word for one small hitch");
		if (const auto rate = judge.Rate(); rate) {
			if (had && rate != last && last && now - last_at < 999) wrong.insert("the rate changed twice within a second");
			if (!had || rate != last) last_at = now;
			if (now - last_at > 1300 && std::abs(*rate - judge.MeasuredRate()) >= 2.5) wrong.insert("an old rate stands: " + two);
			last = rate;
			had  = true;
		}
	});
	for (const char* words: must) {
		std::stringstream one(words);
		std::string       word;
		bool              found = false;
		while (std::getline(one, word, '|')) {
			found = found || Has(all, word.c_str());
		}
		if (!found) wrong.insert(std::string("never said: ") + words);
	}
	if (!wrong.empty() || g_tells) {
		std::printf("%s %s\n", wrong.empty() ? "ok    " : "FAILED", s.name.c_str());
		for (const auto& [text, n]: said) {
			std::printf("         %4d  %s\n", n, text.empty() ? "(nothing)" : text.c_str());
		}
		for (const auto& w: wrong) {
			std::printf("         %s\n", w.c_str());
		}
	}
	g_failed += wrong.empty() ? 0 : 1;
}

// ---- Made-up series

uint32_t g_seed = 7;
double   Noise() { // -1 to 1
	g_seed = static_cast<uint32_t>(uint64_t {g_seed} * 16807 % 2147483647);
	return g_seed / 2147483647.0 * 2 - 1;
}
using Frames = std::vector<double>;
Frames Make(int count, const std::function<double(int)>& f) {
	Frames frames;
	for (int i = 0; i < count; i++) {
		frames.push_back(f(i));
	}
	return frames;
}
Frames Steady(double ms, double seconds, double noise = 1.5) {
	return Make(static_cast<int>(std::lround(seconds * 1000 / ms)), [=](int) { return ms + Noise() * noise; });
}
Frames operator+(Frames a, const Frames& b) {
	a.insert(a.end(), b.begin(), b.end());
	return a;
}
Frames Every(double ms, double seconds, double one, double gap) {
	Frames frames;
	for (double t = 0; t < seconds; t += gap) {
		frames = std::move(frames) + Steady(ms, gap, 0.6) + Frames {one};
	}
	return frames;
}
Frames Wandering(int count) { // a pace that nothing holds
	return Make(count, [](int i) { return 34 + 4 * std::sin(i / 60.0) + 3 * Noise(); });
}
std::vector<Shown> Mixed(int count, int of, const std::function<double(int, int)>& ms) { // every `of`th one is real
	std::vector<Shown> shown;
	for (int i = 0; i < count; i++) {
		shown.push_back({ms(i % of, i), i % of == of - 1 ? PictureKind::Real : PictureKind::Generated});
	}
	return shown;
}

struct Load { // of the machine: by default the worst case for a false limit, a GPU half idle beside a thread that is busy
	double              graphics = 0.5, compute = 0.1, either = 0.6, thread = 95, cap = 120;
	bool                vrr = true;
	std::optional<bool> timer {};
};
Series With(std::string name, Frames frames, const Load& load = {}, std::vector<Shown> shown = {}) {
	Series s {std::move(name), std::move(frames), std::move(shown), {}, {}};
	const double ms          = Length(s) / static_cast<double>(s.frames.size());
	s.machine.refresh_hz     = 120;
	s.machine.frame_limit    = load.cap;
	s.machine.vrr            = load.vrr;
	s.machine.busiest_thread = load.thread;
	s.machine.gpu            = Machine::Gpu {ms, ms * load.graphics, ms * load.compute, ms * load.either, 0.0};
	s.machine.timer          = load.timer;
	if (!s.shown.empty()) s.running.frame_generation.name = "2x";
	return s;
}
void Say(const Series& s, const Words& must, const Words& never) {
	Check(s, Length(s), must, never);
}

void MadeUp() {
	Say(With("25 and 42 ms by turns", Make(500, [](int i) { return (i % 2 ? 42 : 25) + Noise(); })), {"▲ uneven"}, {"limit", "hitch", "slow", "froze"});
	Say(With("one and two refreshes of 60 Hz by turns", Make(600, [](int i) { return i % 2 ? 16.7 : 33.3; })), {"▲ uneven"}, {"limit", "hitch", "slow"});
	Say(With("2x, gaps of 12 and 21", Steady(33, 14, 1), {}, Mixed(850, 2, [](int k, int) { return k ? 12.0 : 21.0; })), {"FG uneven"}, {"limit"});
	Say(With("2x that halves an uneven title evenly", Make(420, [](int i) { return i % 2 ? 42.0 : 25.0; }), {}, Mixed(840, 2, [](int, int i) { return (i >> 1) % 2 ? 21 : 12.5; })), {"▲ uneven"}, {"FG uneven", "limit"});
	Say(With("3x, even", Steady(33.3, 14, 1), {}, Mixed(1260, 3, [](int, int) { return 11.1 + Noise(); })), {"+60"}, {ANY});
	Say(With("3x, both generated ones late", Steady(33.3, 14, 1), {}, Mixed(1260, 3, [](int k, int) { return k == 0 ? 29.0 : 2.0; })), {"FG uneven"}, {});
	Say(With("4x, one gap of four too long", Steady(44, 14, 1), {}, Mixed(1260, 4, [](int k, int) { return k == 3 ? 20.0 : 8.0; })), {"FG uneven"}, {});
	{
		auto s = With("dynamic: an uneven title, shown at an even 60", Make(500, [](int i) { return i * 7 % 3 ? 16.7 : 33.3; }));
		for (int i = 0; i < 700; i++) {
			s.shown.push_back({16.7 + Noise(), i % 4 == 1 ? PictureKind::Generated : PictureKind::Real});
		}
		Say(s, {}, {ANY, "limit"});
	}
	Say(With("2x, a generated one missing every 3 s", Steady(33.3, 14, 1), {}, Mixed(830, 2, [](int, int i) { return i % 180 == 100 ? 33.4 : 16.7 + Noise(); })), {}, {ANY});
	Say(With("2x at 120 shown, gaps of 5 and 11.7", Steady(16.7, 14, 0.3), {}, Mixed(1600, 2, [](int k, int) { return k ? 5.0 : 11.7; })), {"FG uneven"}, {});
	Say(With("120 a second, every tenth 24 ms", Make(1400, [](int i) { return i % 10 ? 8.33 + Noise() * 0.5 : 24; })), {"▲ uneven"}, {"limit", "hitch"});
	Say(With("120 a second, one of 40 ms every 2 s", Every(8.33, 30, 40, 2)), {"4 hitches|5 hitches"}, {"limit", "uneven"});
	Say(With("60, one of 240 ms every 30 s", Steady(16.7, 12) + Frames {240} + Steady(16.7, 30) + Frames {240} + Steady(16.7, 15)), {"hitch 240 ms"}, {"limit", "uneven", "hitches"});
	Say(With("60, one missed refresh every 4 s", Make(1000, [](int i) { return i % 240 == 100 ? 34 : 16.7 + Noise(); })), {}, {ANY});
	Say(With("60, one of 45 ms", Steady(16.7, 8, 0.6) + Frames {45} + Steady(16.7, 12, 0.6)), {}, {ANY, "limit"});
	Say(With("60, a stop of 450 ms every 4 s", Every(16.7, 40, 450, 4)), {"3 stops 450 ms"}, {"limit", "uneven"});
	Say(With("30 held, two of 51.8 ms in 10 s", Make(500, [](int i) { return i % 150 == 60 ? 51.8 : 33.3 + Noise(); })), {}, {ANY, "limit"});
	Say(With("27 and 40 ms by turns: under the line, and nothing false", Make(500, [](int i) { return (i % 2 ? 40 : 27) + Noise() * 0.3; })), {}, {"limit", "hitch", "slow"});

	Say(With("60, a scene at 30, 60", Steady(16.7, 10) + Steady(33.3, 10) + Steady(16.7, 10)), {}, {ANY, "limit"});
	Say(With("60, five seconds at 30, 60", Steady(16.7, 10) + Steady(33.3, 5) + Steady(16.7, 8)), {}, {ANY, "limit"});
	Say(With("120, then 30", Steady(8.33, 10, 0.6) + Steady(33.3, 10)), {}, {ANY, "limit"});
	Say(With("60, then 20", Steady(16.7, 10) + Steady(50, 10, 3)), {}, {ANY, "limit"});
	Say(With("60, 40, 30", Steady(16.7, 8) + Steady(25, 8) + Steady(33.3, 8)), {}, {ANY, "limit"});
	Say(With("held at 24", Steady(41.7, 30, 2)), {}, {ANY, "limit"});
	Say(With("held at 45", Steady(22.2, 30, 1)), {}, {ANY, "limit"});
	Say(With("a rate that waves between 29 and 37", Make(1000, [](int i) { return 30.5 + 3.5 * std::sin(i / 12.0) + Noise(); })), {}, {ANY});
	Say(With("59.5 a second", Steady(16.8, 60, 1)), {}, {ANY});
	Say(With("a title of 60 that crawls at 31: its own rate is not known", Steady(32, 14, 4), {.graphics = 0.9, .either = 0.92}), {}, {ANY, "limit"});

	Say(With("a row of 28 of 45 to 65 ms", Steady(16.7, 6) + Make(28, [](int) { return 55 + Noise() * 9; }) + Steady(16.7, 5)), {"slow 1."}, {"limit", "uneven"});
	Say(With("four seconds of 40 to 120 ms", Steady(16.7, 6) + Make(50, [](int) { return 80 + Noise() * 40; }) + Steady(16.7, 5)), {"slow "}, {"limit"});
	Say(With("20 s of 600 ms each", Steady(16.7, 6) + Make(33, [](int) { return 600 + Noise() * 20; })), {"stops 0.6 s"}, {"limit"});
	{
		const auto s = With("it stands, and still does", Steady(16.7, 10));
		Check(s, 13400, {"froze 3 s", "– fps"}, {"limit", "slow", "hitch"});
	}

	// What may look like a limit of the CPU.
	Say(With("a limiter of the title's own at 50, on a clock", [] {
		    double before = 0;
		    return Make(700, [&before](int i) {
			    const double at = (i + 1) * 20 + Noise() * 1.5, ms = at - before;
			    before = at;
			    return ms;
		    });
	    }()), {}, {ANY, "limit"});
	Say(With("a limiter that sleeps 20 ms, 20 minutes", Steady(20, 1200, 3)), {}, {ANY, "limit"});
	Say(With("a free pace, no thread busy", Wandering(600), {.thread = 60}), {}, {ANY, "limit"});
	Say(With("a free pace at a fixed refresh", Wandering(900), {.vrr = false}), {}, {ANY, "limit"});
	Say(With("compute holds it up", Make(900, [](int i) { return 18 + 2 * std::sin(i / 60.0) + Noise(); }), {.graphics = 0.75, .compute = 0.97, .either = 0.98, .thread = 85}), {}, {ANY, "limit"});
	Say(With("70 to 110 a second, GPU at 90 %", Make(1200, [](int i) { return 11.5 + 2.5 * std::sin(i / 60.0) + Noise() * 0.7; }), {.graphics = 0.9, .either = 0.92}), {}, {ANY, "limit"});
	{
		Frames frames;
		for (int i = 0; i < 12; i++) {
			frames = std::move(frames) + Steady(i % 2 ? 25 : 33.3, 3, 1);
		}
		Say(With("the title's cap, 30 and 40 by turns", frames), {}, {ANY, "limit"});
	}
	Say(With("the title's cap, drifting from 30 to 36", Make(2000, [](int i) { return 30.55 - 2.75 * std::cos(i / 105.0) + Noise() * 0.5; })), {}, {ANY, "limit"});
	{
		auto frames = Wandering(900);
		for (double& f: frames) {
			f *= 0.73;
		}
		Say(With("at Steam's limit of 40", frames, {.cap = 40}), {}, {ANY, "limit"});
	}
	Say(With("a steady scene, and nobody sees whether it waits for a timer", Steady(35, 60, 2.5)), {}, {ANY, "limit"});
	Say(With("the same, and it does not", Steady(35, 60, 2.5), {.timer = false}), {"CPU limit"}, {"GPU"});
	Say(With("a limiter, and it is seen", Steady(20, 60, 3), {.timer = true}), {}, {"limit"});
	Say(With("graphics and compute at the same time", Wandering(1200), {.graphics = 0.55, .compute = 0.3, .either = 0.55, .thread = 90, .timer = false}), {"CPU limit"}, {"GPU"});
	Say(With("one after the other", Wandering(1200), {.graphics = 0.55, .compute = 0.3, .either = 0.85, .thread = 90, .timer = false}), {}, {"limit"});
	Say(With("a limit is not told across stops", Every(16.7, 40, 450, 4), {.timer = false}), {"stops"}, {"limit"});

	// Each of these is kept quiet by one rule alone: the title waits for no timer, half the GPU is idle, a thread is busy.
	Say(With("free, and a fixed refresh", Wandering(1200), {.vrr = false, .timer = false}), {}, {"limit"});
	Say(With("free, and no thread is busy", Wandering(1200), {.thread = 79, .timer = false}), {}, {"limit"});
	Say(With("free, and a thread is", Wandering(1200), {.thread = 80, .timer = false}), {"CPU limit"}, {});
	Say(With("at Steam's limit of 45, which is no refresh step", Steady(22.3, 20, 4), {.cap = 45, .timer = false}), {}, {"limit"});
	Say(With("the same without it", Steady(22.3, 20, 4), {.timer = false}), {"CPU limit"}, {});
	Say(With("on a refresh step", Steady(25.1, 20, 4), {.timer = false}), {}, {"limit"});
	Say(With("on one, but for a missed refresh now and then", Every(16.83, 30, 41, 1.25), {.timer = false}), {}, {"limit", ANY});
	Say(With("graphics at work for all of a frame", Wandering(1200), {.graphics = 0.97, .either = 0.98}), {"GPU limit"}, {"CPU"});
	{
		auto waits                = With("and standing for signals for a tenth of it", Wandering(1200), {.graphics = 0.97, .either = 0.98});
		waits.machine.gpu->waits = waits.machine.gpu->frame * 0.1;
		Say(waits, {}, {"limit"});
	}
	Say(With("three late ones in five seconds are hitches yet", Every(16.7, 30, 60, 1.6)), {"6 hitches"}, {"uneven"});
	{
		Frames row = Steady(16.7, 6);
		for (int i = 0; i < 5; i++) {
			row = std::move(row) + Frames {55, 55, 55, 55, 16.7};
		}
		Say(With("an ordinary one between does not end a row", row + Steady(16.7, 5)), {"slow 1."}, {"hitches"});
	}

	auto low = With("60 MB free and no stall: normal on this machine", Steady(16.7, 12));
	Say(low, {}, {ANY, "memory"});
	low.name                  = "one second in ten stood for memory";
	low.machine.stall_percent = 14;
	Say(low, {"memory short"}, {});
	low.name                = "and a state says so already";
	low.machine.memory_told = true;
	Say(low, {}, {"memory"});
	low.name    = "Kyty's own rule";
	low.machine             = {};
	low.machine.memory_rule = true;
	Say(low, {"memory short"}, {});
}

// ---- Recordings

void Recorded(const std::string& file) {
	struct Truth {
		Words now_must, now_never;     // with what is measured today
		Words later_must, later_never; // with clock stamps, and nobody who sees the title's timer
	};
	const std::map<std::string, Truth> truths {
	    {"smooth60", {{}, {ANY}, {}, {ANY, "limit"}}},
	    {"gpu_limited", {{}, {ANY}, {"GPU limit"}, {ANY, "CPU"}}},
	    {"cpu_limited", {{}, {ANY}, {}, {ANY, "GPU"}}},
	    {"fg_even", {{"+33"}, {ANY}, {"GPU limit"}, {ANY, "CPU"}}},
	    {"fg_uneven", {{"▲ FG uneven"}, {}, {"▲ FG uneven"}, {"CPU"}}},
	    {"freeze_loading", {{"6 stops 4.4 s"}, {"memory"}, {}, {"limit"}}},
	    {"hard_case", {{"3 hitches"}, {"uneven"}, {}, {"limit"}}},
	    {"hitch_gpu_job", {{"slow 1."}, {"uneven"}, {}, {"limit"}}},
	    {"capped30_menu", {{}, {ANY}, {}, {ANY, "limit"}}},
	};
	size_t found = 0;
	for (auto s: Read(file)) {
		const auto it = truths.find(s.name);
		if (it == truths.end()) continue;
		found++;
		const auto& [name, truth] = *it;
		const auto gpu            = s.machine.gpu;
		s.machine.gpu.reset();
		s.name = name + ", as measured today";
		Say(s, truth.now_must, truth.now_never);
		s.machine.gpu = gpu;
		s.name        = name + ", with clock stamps";
		Say(s, truth.later_must, truth.later_never);
		s.machine.timer = name == "capped30_menu";
		s.name          = name + ", and the title's timer seen";
		if (name == "cpu_limited") {
			Say(s, {"CPU limit"}, {ANY, "GPU"});
		} else {
			Say(s, truth.later_must, truth.later_never);
		}
		if (name == "fg_uneven") {
			const auto gaps = Replay(s, Length(s)).UnevenGaps();
			g_cases++;
			if (gaps.real > 2 || gaps.generated < 25) {
				g_failed++;
				std::printf("FAILED fg_uneven: real after %.1f ms, generated after %.1f\n", gaps.real, gaps.generated);
			}
		}
		if (name == "freeze_loading") {
			const auto list = Replay(s, Length(s)).List();
			g_cases++;
			if (list.empty() || !list.front().fresh || list.front().trouble.word != Word::Stops) {
				g_failed++;
				std::printf("FAILED freeze_loading: its stops are not in the list\n");
			}
		}
	}
	if (found != truths.size()) {
		g_failed++;
		std::printf("FAILED %zu of %zu recordings in %s\n", found, truths.size(), file.c_str());
	}
}

void Ends(const char* name, const Series& s, const char* end) {
	g_cases++;
	const std::string line = LineText(Replay(s, Length(s)), s.running, Level::Line), tail = end;
	if (!line.ends_with(tail) || Count(line, ANY) > 1) {
		g_failed++;
		std::printf("FAILED %s: \"%s\", not \"...%s\"\n", name, line.c_str(), end);
	}
}

void Expect(bool ok, const char* what) {
	g_cases++;
	if (!ok) {
		g_failed++;
		std::printf("FAILED %s\n", what);
	}
}

Feature As(std::string name, State state = State::AsAsked, std::string reason = {}, std::string instead = {}) {
	return {std::move(name), state, std::move(reason), std::move(instead)};
}

void States() {
	auto s    = With("states", Steady(16.7, 6));
	auto ends = [&s](const char* name, Running running, const char* end) {
		s.running = std::move(running);
		Ends(name, s, end);
	};
	ends("nothing asked for", {}, "60 fps");
	ends("an upscaler", {As("FSR 4"), {}}, "fps  FSR 4");
	ends("and frame generation", {As("DLSS"), As("2x")}, "fps  DLSS · FG 2x");
	ends("paused: what runs as asked goes", {As("FSR 4"), As("2x", State::Paused, "memory")}, "fps  FG paused: memory");
	ends("both differ", {As("FSR 4", State::Off, "files missing"), As("2x", State::Paused, "limit 30")}, "fps  FSR 4 off: files missing · FG paused: limit 30");
	ends("without a reason", {As("FSR 4", State::Paused), {}}, "fps  FSR 4 paused");
	ends("not needed is no trouble", {As("FSR 3.1"), As("2x", State::NotNeeded, "limit 60")}, "fps  FSR 3.1 · FG not needed");
	ends("another one runs", {As("Full", State::Instead, "", "FSR 4 Lite"), {}}, "fps  FSR 4 Lite, not Full");
	ends("another cadence", {As("FSR 4"), As("2x", State::Instead, "", "FG dynamic")}, "fps  FG dynamic, not 2x");
	s.machine.link = Machine::Link {8, 61.4, false};
	ends("lost pictures, KytyLink's own sign is up", {}, "fps  Link 61 ms 8 lost/s");
	s.machine.link->headset = true;
	ends("lost pictures, in a headset", {}, "fps ▲ Link 61 ms 8 lost/s");
	Expect(LineText(Replay(s, Length(s)), {}, Level::Fps) == "60 fps ▲ Link 61 ms 8 lost/s", "a headset's lost pictures have no word beside the rate alone");
	s.machine.link->dropped = 0;
	ends("only late: no sign", {}, "60 fps  Link 61 ms");
	s.machine.link->total_ms = 16;
	ends("in time: still there", {}, "60 fps  Link 16 ms");
	Expect(LineText(Replay(s, Length(s)), {}, Level::Fps) == "60 fps", "the rate alone tells of a link that is well");
	s.machine.link->total_ms = 0;
	ends("the app does not tell its part", {}, "60 fps  Link on");
	s.machine.link.reset();
	ends("no app", {}, "60 fps");
	auto uneven = With("uneven", Steady(33, 14, 1), {}, Mixed(850, 2, [](int k, int) { return k ? 12.0 : 21.0; }));
	uneven.running      = {As("DLSS"), As("2x")};
	uneven.machine.link = Machine::Link {8, 61.4, true};
	Ends("one sign for both", uneven, "▲ FG uneven  DLSS · FG 2x  Link 61 ms 8 lost/s");
}

// The box's governor: 90, 85, 1963 MHz.
void Warms() {
	struct Look {
		double celsius, mhz, busy = 100;
	};
	const std::optional<Heat::Limits> limits = Heat::Limits {90, 85, 1963};
	const auto after = [](const std::vector<Look>& looks, const std::optional<Heat::Limits>& by) {
		Heat        heat;
		std::string said;
		for (const auto& look: looks) {
			const Warn warn = heat.Step(by, look.celsius, look.mhz, look.busy);
			said += warn == Warn::Hot ? 'H' : warn == Warn::Near ? 'n' : '-';
		}
		return said;
	};
	Expect(after({{84, 1963}, {87, 1963}}, limits) == "--", "warm, at the full clock");
	Expect(after({{88, 1963}, {90, 1963}, {91, 1963}}, limits) == "nnn", "at the limit, the clock untouched");
	Expect(after({{91, 1953}, {90, 1843}, {86, 1843}, {84, 1963}}, limits) == "nHH-", "over it, the clock lowered until it is given back");
	Expect(after({{91, 1963}, {90, 900, 30}}, limits) == "nn", "a low clock for lack of work is not the heat's");
	Expect(after({{80, 1200}, {85, 1500}}, limits) == "--", "a low clock that was never over the limit");
	Expect(after({{88, 1963}, {87, 1963}, {86, 1963}, {85, 1963}}, limits) == "nnn-", "it flickers at the edge");
	Expect(after({{95, 1000}}, {}) == "-", "a limit that nobody told");
	Expect(Heat {}.Step(limits, {}, 1000, 100) == Warn::None, "a sensor that nobody can read");
	// PPSA07631 on 2026-12-27, every ten seconds or so from its start until after its end: up to 88 degrees, and the clock was never lowered while it was above 80.
	const std::vector<double> run {59, 58, 55, 54, 54, 54, 60, 57, 55, 61, 57, 55, 54, 53, 64, 67, 62, 60, 59, 76, 77, 78, 78, 80, 80, 82, 79, 82, 82, 81, 82, 82, 83, 82, 81, 82, 82, 83, 84, 84,
	                               84, 84, 85, 85, 83, 85, 83, 83, 85, 84, 86, 85, 86, 86, 85, 86, 84, 85, 85, 85, 86, 87, 86, 85, 86, 86, 86, 86, 85, 86, 85, 86, 86, 87, 86, 85, 87, 86, 87, 87,
	                               85, 87, 87, 84, 87, 86, 86, 87, 87, 87, 88, 87, 87, 87, 88, 87, 87, 87, 71, 66, 64, 61, 69, 65, 64, 71, 66, 65, 73, 70, 65, 73, 66, 64, 73, 69};
	std::vector<Look> looks;
	for (const double celsius: run) {
		looks.push_back({celsius, celsius >= 80 ? 1963.0 : 1000.0});
	}
	const std::string said = after(looks, limits);
	Expect(said.find('H') == std::string::npos && std::count(said.begin(), said.end(), 'n') == 8, "the recorded run");

	Machine machine;
	Expect(MemoryWarn(machine) == Warn::None, "memory that is well has a colour");
	machine.memory_told = true;
	Expect(MemoryWarn(machine) == Warn::Near, "a stage is off for memory");
	machine.stall_percent = 9;
	Expect(MemoryWarn(machine) == Warn::Near, "a small stall");
	machine.stall_percent = 10;
	Expect(MemoryWarn(machine) == Warn::Hot, "a tenth of the time stood");
}

void Marks() {
	const auto late = [](const Frames& frames) {
		const auto s     = With("", frames);
		const auto judge = Replay(s, Length(s));
		size_t     n     = 0;
		for (uint64_t i = judge.All().Begin(); i < judge.All().End(); i++) {
			n += judge.All()[i].late ? 1 : 0;
		}
		return n;
	};
	const auto fast = [] { return Steady(8.33, 2, 0.2); };
	Expect(late(fast() + Frames {15.6} + fast()) == 0, "7 ms more than usual at 120 a second is less than a refresh");
	Expect(late(fast() + Frames {17.5} + fast()) == 1, "9 ms more is late");
	const auto stop = With("", Steady(16.7, 10) + Frames {900} + Steady(16.7, 3));
	Expect(!Replay(stop, Length(stop)).Fair(), "no mean tells anything across a stop of 0.9 s");
	Expect(Replay(stop, 9000).Fair(), "before it one does");
	Expect(std::abs(Replay(stop, Length(stop) - 2000).MeasuredRate() - 60) < 2, "a stop of 0.9 s is named, and no part of the rate");
}

// What a replay from beginning to end does not have: the world around it changes.
struct Live {
	Judge   judge;
	Machine machine;
	Running running;
	double  now = 0, ticked = 0;

	std::set<std::string> Give(const Frames& frames, bool generated = false) { // and what was said meanwhile
		std::set<std::string> said;
		for (const double ms: frames) {
			for (int i = generated ? 0 : 1; i < 2; i++) {
				now += generated ? ms / 2 : ms;
				Look(said); // (until just before it)
				judge.Shown(now, generated ? ms / 2 : ms, i == 0 ? PictureKind::Generated : PictureKind::Real);
			}
			judge.Frame(now, ms);
		}
		return said;
	}
	std::set<std::string> Wait(double ms) {
		std::set<std::string> said;
		for (const double end = now + ms; now < end; now += 50) {
			Look(said);
		}
		return said;
	}
	void Look(std::set<std::string>& said) {
		for (; now - ticked >= Judge::TICK_MS; ticked += Judge::TICK_MS) {
			judge.Tick(ticked + Judge::TICK_MS, machine);
			said.insert(LineText(judge, running, Level::Line));
		}
	}
};
bool Any(const std::set<std::string>& said, const char* word) {
	return std::any_of(said.begin(), said.end(), [word](const std::string& line) { return Has(line, word); });
}

void Changes() {
	{
		Live live;
		live.judge.Generates(true);
		live.Give(Steady(33.3, 10, 4), true);
		live.judge.Generates(false);
		Expect(!Any(live.Give(Steady(33.3, 15, 8)), ANY), "frame generation goes, and the title is not slow for that");
		live.judge.Generates(true);
		Expect(!Any(live.Give(Steady(33.3, 15, 4), true), ANY), "it comes, and nothing is uneven for that");
	}
	{
		Live live;
		live.Give(Steady(16.7, 10));
		live.judge.Paused(true);
		Expect(!Any(live.Wait(60000), ANY), "a paused title is not frozen");
		Expect(live.judge.IsPaused() && live.judge.Rate() == 60 && live.judge.Fair() && live.judge.Seen() < live.now - 59000, "and what was known of it stays");
		live.judge.Paused(false);
		auto said = live.Wait(900); // (its first picture is not there at once)
		live.judge.Shown(live.now, 60900, PictureKind::Real);
		live.judge.Tick(live.now + 1, live.machine);
		said.insert(LineText(live.judge, live.running, Level::Line));
		said.merge(live.Give(Steady(16.7, 12)));
		Expect(!Any(said, ANY) && live.judge.Fair() && live.judge.Rate() == 60, "nor when it goes on");
		Expect(Any(live.Give(Frames {3000} + Steady(16.7, 1)), "froze 3.0 s"), "and after that a freeze is one again");
	}
	{
		Live live;
		live.Give(Steady(16.7, 10) + Frames(14, 150) + Frames {3000});
		Expect(Any(live.Give(Steady(16.7, 5)), "froze 3.0 s") || live.judge.Now().word == Word::Stops, "a stop is seen right behind a short change of pace");
		Expect(live.judge.MeasuredRate() > 55, "and is no part of the rate");
	}
	{
		Live live;
		live.Give(Steady(16.7, 10) + Make(180, [](int i) { return i % 2 ? 62.0 : 40.0; }) + Frames {1500});
		auto said = live.Give(Make(20, [](int i) { return i % 2 ? 62.0 : 40.0; }));
		Expect(live.judge.MeasuredRate() > 15, "a stop within a row that becomes the pace is no part of the rate");
		said.merge(live.Give(Make(80, [](int i) { return i % 2 ? 62.0 : 40.0; })));
		Expect(Any(said, "froze 1.5 s") || Any(said, "stops"), "it is told");
		Expect(!live.judge.List().empty(), "and stays in the list");
	}
	{
		Live live; // looked at every 20 s only, each time at the end of two uneven seconds
		live.machine = {};
		for (int i = 0; i < 4; i++) {
			for (const double ms: Steady(33.3, 18, 1) + Make(60, [](int k) { return k % 2 ? 42.0 : 25.0; })) {
				live.now += ms;
				live.judge.Shown(live.now, ms, PictureKind::Real);
			}
			live.judge.Tick(live.now, live.machine);
		}
		Expect(!live.judge.Now(), "two looks far apart are not a second that was uneven all along");
	}
	{
		Live live; // only pictures shown, and no word of the title's frames
		live.machine.refresh_hz     = 120;
		live.machine.busiest_thread = 95;
		live.machine.gpu            = Machine::Gpu {34, 17, 3, 20, 0};
		live.machine.timer          = false;
		std::set<std::string> said;
		for (const double ms: Wandering(600)) {
			live.now += ms;
			live.judge.Shown(live.now, ms, PictureKind::Real);
			live.Look(said);
		}
		Expect(Any(said, "CPU limit"), "without frame generation a picture shown is a frame");
	}
	{
		Live live;
		live.Give(Steady(16.7, 10));
		const uint64_t before = live.judge.All().End();
		for (const double ms: {std::nan(""), HUGE_VAL, -5.0}) {
			live.judge.Shown(live.now, ms, PictureKind::Real);
		}
		Expect(live.judge.All().End() == before, "a time that cannot be is no picture");
		live.Give(Frames(300, 1e-9) + Steady(16.7, 12));
		Expect(live.judge.Rate() == 60 && !live.judge.Now(), "300 at once do no harm");
	}
}

// It runs for hours, for every picture: what it keeps has an end, and a picture asks for no memory.
void Bounded() {
	Judge    judge;
	double   now = 0, tick = 0;
	uint64_t asked = 0;
	for (int i = 0; i < 400000; i++) {
		const double ms = i % 5000 > 4500 ? 60 + i * 7 % 31 : i % 97 == 0 ? 60 + i % 31 : 8.3;
		now += ms;
		const uint64_t before = g_asked;
		judge.Shown(now, ms, PictureKind::Real);
		judge.Frame(now, ms);
		asked += i > 5000 ? g_asked - before : 0; // (until then the list of troubles grows)
		if (now - tick >= Judge::TICK_MS) {
			tick = now;
			judge.Tick(now, {});
		}
	}
	const auto& all = judge.All();
	Expect(all.End() == 400000 && all.End() - all.Begin() == Pictures::MOST && judge.List().size() <= 3 && judge.Events() <= 65, "it keeps more than it should");
	Expect(asked <= 2, "a picture asks for memory");
}

// The row that says how the picture is made.
void Sizes() {
	const auto row = [](Figures::Picture picture) {
		Figures f;
		f.picture = std::move(picture);
		for (const auto& r: Arrange(Judge {}, f, Level::Full, [](std::string_view text, float size) { return static_cast<float>(text.size()) * size / 2; }).rows) {
			if (r.label == "Picture" && r.values.size() == 1) return r.values[0].text;
		}
		return std::string("no row");
	};
	const auto is = [&row](Figures::Picture picture, const std::string& text) {
		g_cases++;
		const auto got = row(std::move(picture));
		Expect(got == text, ("the picture: " + got + ", not " + text).c_str());
	};
	is({1296, false, "FSR 4 Lite", 2160}, "1296p → FSR 4 Lite → 4K");
	is({720, false, "QSSR", 1440}, "720p → QSSR → 1440p");
	is({1440, true, "", 2160}, "up to 1440p → 4K"); // the game's own upscales
	is({720, false, "", 2160, true}, "720p → stretched → 4K"); // it does not: the game's last pass stretches the picture
	is({2160, false, "", 2160, true}, "4K");
	is({1296, true, "QSSR", 2160, false, 864}, "864p (up to 1296p) → QSSR → 4K"); // it changes, and the last picture's is known
	is({1296, true, "", 2160, false, 1296}, "1296p → 4K");
	const auto width = [](int now, int most = 1296) {
		Figures f;
		f.picture = Figures::Picture {most, true, "FSR 4 Lite", 1440, false, now};
		return Arrange(Judge {}, f, Level::Full, [](std::string_view text, float size) { return static_cast<float>(text.size()) * size / 2; }).width;
	};
	g_cases++;
	Expect(width(864) == width(1296) && width(864) > width(0) && width(864, 2160) == width(1440, 2160) && width(864, 2160) == width(2160, 2160), "the panel's width goes with the size that the game renders at");
}

// Which threads are busy, and how much, changes all the time: the panel stays as wide.
void Loads() {
	const auto width = [](double load, std::string name, double cpu) {
		Figures f;
		f.cpu_percent = cpu;
		f.cpu_celsius = 80;
		f.threads     = {{std::move(name), load}, {"audio", 6}};
		return Arrange(Judge {}, f, Level::Full, [](std::string_view text, float size) { return static_cast<float>(text.size()) * size; }).width;
	};
	const float usual = width(43, "guest_gpu", 24);
	g_cases++;
	Expect(usual > 0 && width(100, "guest_gpu", 24) == usual && width(9, "Foreground Work", 7) == usual && width(43, "a", 100) == usual, "the panel's width goes with the threads");
}

// The times in the list: a second of the day once told stays, however the looks fall between the seconds.
void Times() {
	DayClock     clock;
	const double zero = 86400 - 100.3; // (the day ends in between)
	std::set<double> told;
	for (double ms = 0; ms < 400000; ms += 517) {
		told.insert(clock.Began(std::fmod(zero + ms / 1000 + (static_cast<int>(ms) % 3) * 0.004, 86400), ms)); // (a clock is steered a little)
	}
	g_cases++;
	Expect(told.size() == 1 && std::abs(*told.begin() - zero) < 0.01, "the clock of the list moves");
	g_cases++;
	Expect(std::abs(clock.Began(zero + 400 - 86400 + 3600, 400000) - (zero + 3600 - 86400)) < 0.01, "a clock that was set is not followed");

	Judge judge;
	for (double now = 0, ms = 0; now < 60000; now += ms) {
		ms = now > 30000 && now < 30050 ? 200 : 16.7;
		judge.Shown(now + ms, ms, PictureKind::Real);
		judge.Tick(now + ms, {});
	}
	Figures f;
	const auto at = [&](std::optional<double> began) {
		f.began = began;
		for (const auto& r: Arrange(judge, f, Level::Full, [](std::string_view text, float size) { return static_cast<float>(text.size()) * size / 2; }).rows) {
			if (r.kind == Row::Kind::Trouble) return r.at;
		}
		return std::string("no row");
	};
	const double hitch = judge.List().empty() ? 0 : judge.List()[0].at / 1000;
	g_cases++;
	Expect(at(3600 - hitch + 0.9) == "01:00:00" && at(3600 - hitch - 0.1) == "00:59:59" && at(-hitch - 0.1) == "23:59:59" && at({}).empty(), ("the time of a hitch: " + at(3600 - hitch + 0.9)).c_str());
}

void Print(const std::string& file) {
	for (const auto& s: Read(file)) {
		std::printf("== %s\n", s.name.c_str());
		const auto judge = Replay(s, Length(s), [&s](const Judge& j, double now) {
			std::printf("%.0f|%s|%s|%.3f|%d", std::floor(now + 0.5), LineText(j, s.running, Level::Fps).c_str(), LimitText(j.Limit(Level::Panel)), j.MeasuredRate(), j.Fair());
			for (const auto& told: j.List()) std::printf("|%s %.0f %d", TroubleText(told.trouble).c_str(), std::floor(told.at + 0.5), told.fresh);
			std::puts("");
		});
		const auto gaps = judge.UnevenGaps();
		std::printf("beat %.3f, gaps %.2f %.2f\n", judge.Beat(), gaps.real, gaps.generated);
	}
}

} // namespace

int main(int argc, char** argv) {
	g_tells = argc > 1 && std::strcmp(argv[1], "-v") == 0;
	if (argc > 1 && !g_tells) {
		Print(argv[1]);
		return 0;
	}
	Recorded(KYTY_OVERLAY_RECORDINGS);
	MadeUp();
	States();
	Warms();
	Marks();
	Changes();
	Bounded();
	Sizes();
	Loads();
	Times();
	std::printf("OverlayRulesTests: %d cases, %zu moments, %d failed\n", g_cases, g_moments, g_failed);
	return g_failed != 0 ? 1 : 0;
}
