#include "graphics/presentation/overlayRules.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace Libs::Graphics::OverlayRules {

namespace {

// Each with its reason. Times in milliseconds.

// A new number at most once a second: when it is off by two, or by one for over a second (clearly by one, or 59.5 would flicker).
constexpr double RATE_OVER = 2000, RATE_REST = 1000, RATE_STEP = 0.8, RATE_JUMP = 1.5;
// The beat comes from the last 60 ordinary pictures: half a second at 120 a second, two at 30.
constexpr size_t USUAL_MOST = 60, USUAL_LEAST = 20;
// One missed picture is two beats; a quarter of one is left for jitter. And a refresh of a 120 Hz display longer: less cannot be told apart on it.
constexpr double LATE_TIMES = 1.75, LATE_LEAST = 8.3;
// A hitch counts from 1/24 s on, where movement ends, or from two missed pictures on if that is 25 ms: at 120 a second one stumbles long before 42.
constexpr double HITCH = 42, HITCH_TIMES = 3, HITCH_LEAST = 25;
constexpr double HITCH_ALONE = 100; // a single one below has a mark in the graph, and no word
// A quarter of a second is a stop when there are several, half a second is one by itself and no part of the rate.
constexpr double STOP = 250, FROZE = 500;
// "slow": five late ones in a row; one ordinary one in between does not end it.
constexpr uint32_t ROW = 5;
constexpr double   ROW_SHARE = 0.75;
// Two seconds of late pictures that are even among themselves are a new pace and no trouble. After ten seconds nothing older is left to compare with.
constexpr uint32_t PACE_PICTURES = 10;
constexpr double   PACE_OVER = 2000, PACE_NEAR = 0.15, PACE_EVEN = 0.8, PACE_LONGEST = 10000;
constexpr double   SHOWN_FOR = 10000; // a word stands, and counts, for as long as its picture is in the graph
constexpr double   JOINED    = 1000;  // in the list: lived through as one
constexpr size_t   EVENTS_MOST = 64;
constexpr size_t PICTURES_IN_A_ROW = 1024; // more than ten seconds of late ones can be
// Two neighbouring gaps differ when one is half as long again, and by a refresh of 120 Hz, or by 0.4 beats beside generated pictures if that is less.
constexpr double PAIR_TIMES = 1.5, PAIR_LEAST = 8, PAIR_BEATS = 0.4, PAIR_OVER = 2000;
constexpr size_t PAIR_PICTURES = 12;
// Nearly every second step: 2x that alternates gives all of them, 3x two of three, 4x two of four.
constexpr double UNEVEN_ON = 0.45, UNEVEN_OFF = 0.30, UNEVEN_ON_AFTER = 1000, UNEVEN_OFF_AFTER = 3000;
constexpr double OFTEN_OVER = 5000; // or a late picture a second, for five
constexpr size_t OFTEN_ON = 5, OFTEN_OFF = 2;
// CPU: a fifth of a frame without GPU work is more than handing it over costs, and the busiest thread has little left. GPU: next to nothing of the frame is left.
constexpr double CPU_ON = 0.80, CPU_OFF = 0.85, CPU_THREAD = 80, GPU_ON = 0.95, GPU_OFF = 0.92, GPU_WAITS = 0.05;
constexpr double LIMIT_AFTER = 3000, LIMIT_FIRST = 5000;
constexpr double AT_LIMIT = 0.97, NEAR_STEP = 0.02; // the frame limit, or a refresh step, explains the rate
// Two seconds within 3 % look like a clock's: one such stretch in ten seconds, and a limiter of the title's own may set the rate.
constexpr double CLOCKED_NEAR = 0.03, CLOCKED_PART = 500;
constexpr size_t CLOCKED_PARTS = 4, PART_PICTURES = 5;
constexpr double UNFAIR = 0.05; // more of the time than this in stops and rows: no mean tells anything
constexpr double STALL  = 10;   // per cent of ten seconds: one second in which nothing could run
// Two degrees before the governor's limit, held for two more: the sensor goes up and down by one.
constexpr double HEAT_NEAR = 2, HEAT_HELD = 4;
constexpr double HEAT_CLOCK = 10, HEAT_WORK = 65; // MHz under the most that is allowed, which it does not hold to the last one; per cent: with less work the clock is low by itself

// The one at `share` of the way from the smallest to the largest. `v` is put out of order.
double Quantile(std::vector<double>& v, double share) {
	const auto at = v.begin() + static_cast<ptrdiff_t>(std::min(v.size() - 1, static_cast<size_t>(share * static_cast<double>(v.size()))));
	std::nth_element(v.begin(), at, v.end());
	return *at;
}

// Half of two neighbours, the middle one: 25 and 42 by turns have the beat 33.5.
double BeatOf(const std::vector<double>& gaps, std::vector<double>& v) {
	v.clear();
	if (gaps.size() < 3) {
		v = gaps;
	} else {
		for (size_t i = 1; i < gaps.size(); i++) {
			v.push_back((gaps[i] + gaps[i - 1]) / 2);
		}
	}
	return v.empty() ? 0.0 : Quantile(v, 0.5);
}

double Sum(const std::vector<double>& v) {
	double sum = 0;
	for (const double x: v) {
		sum += x;
	}
	return sum;
}

int Rounded(double v) {
	return static_cast<int>(std::floor(v + 0.5));
}

[[gnu::format(printf, 1, 2)]] std::string Text(const char* format, ...) {
	char    buffer[96];
	va_list args;
	va_start(args, format);
	std::vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	return buffer;
}

std::string Duration(double ms) {
	return ms >= FROZE ? Text("%.1f s", ms / 1000) : Text("%d ms", Rounded(ms));
}

} // namespace

std::string TroubleText(const Trouble& trouble, bool how_long) {
	switch (trouble.word) {
		case Word::Stands: return Text("froze %d s", static_cast<int>(trouble.ms / 1000));
		case Word::Stops: return Text("%u stops", trouble.count) + (how_long ? " " + Duration(trouble.ms) : "");
		case Word::Froze: return "froze " + Duration(trouble.ms);
		case Word::Slow: return Text("slow %.1f s", trouble.ms / 1000);
		case Word::Hitches: return Text("%u hitches", trouble.count);
		case Word::Hitch: return how_long ? Text("hitch %d ms", Rounded(trouble.ms)) : "hitch";
		case Word::Uneven: return "uneven";
		case Word::FgUneven: return "FG uneven";
		case Word::MemoryShort: return "memory short";
		case Word::None: break;
	}
	return {};
}

const char* LimitText(RateLimit limit) {
	switch (limit) {
		case RateLimit::Gpu: return "GPU limit";
		case RateLimit::Cpu: return "CPU limit";
		case RateLimit::None: break;
	}
	return "";
}

bool Judge::IsRow(const Event& e) {
	return e.late >= ROW;
}

bool Judge::Counts(const Event& e) {
	return e.worst >= HITCH || (e.worst >= HITCH_TIMES * e.usual && e.worst >= HITCH_LEAST);
}

// Stops first; else rows or hitches, whichever cost more time. `alone`: also a single small hitch, for the list.
Trouble Judge::Describe(const std::vector<Event>& events, bool alone) {
	uint32_t stops = 0, hitches = 0;
	double   longest = 0, slow = 0, slow_lost = 0, hitches_lost = 0, first_hitch = 0;
	for (const auto& e: events) {
		stops += e.stops;
		if (e.stops != 0) {
			longest = std::max(longest, e.worst);
		}
		if (IsRow(e)) {
			slow += e.to - e.from;
			slow_lost += e.lost;
		} else if (Counts(e)) {
			first_hitch = hitches++ == 0 ? e.worst : first_hitch;
			hitches_lost += e.lost;
		}
	}
	if (stops > 1) {
		return {Word::Stops, stops, longest};
	}
	if (longest >= FROZE) {
		return {Word::Froze, 1, longest};
	}
	if (slow > 0 && slow_lost >= hitches_lost) {
		return {Word::Slow, 0, slow};
	}
	if (hitches > 1) {
		return {Word::Hitches, hitches, 0};
	}
	return hitches == 1 && (alone || first_hitch >= HITCH_ALONE) ? Trouble {Word::Hitch, 1, first_hitch} : Trouble {};
}

bool Judge::Late(double ms) const {
	return ms >= LATE_TIMES * m_longer && ms >= m_longer + LATE_LEAST;
}

Judge::Judge() {
	m_usual.reserve(USUAL_MOST + 1);
	for (auto* v: {&m_late, &m_moving, &m_sorted}) {
		v->reserve(PICTURES_IN_A_ROW);
	}
}

void Judge::Close() {
	if (!m_open) {
		return;
	}
	if (m_events.size() == EVENTS_MOST) {
		m_events.erase(m_events.begin());
	}
	m_events.push_back(*m_open);
	m_open.reset();
}

void Judge::Generates(bool on) {
	if (on == m_generates) {
		return;
	}
	m_generates = on;
	Close();
	m_usual.clear();
	m_learns = true;
	m_uneven = {};
}

void Judge::Paused(bool on) {
	if (on && !m_paused) {
		Close();
		m_stands = 0;
	}
	m_skips_shown = m_skips_frame = m_skips_shown || on;
	m_paused                      = on;
}

void Judge::Shown(double at, double ms, PictureKind kind) {
	if (!std::isfinite(ms) || ms < 0) {
		return;
	}
	m_last_at = at;
	if (m_skips_shown) { // the first one after a pause
		m_skips_shown = m_paused;
		return;
	}
	if (!m_generates && kind == PictureKind::Real) {
		m_frames.Add({at, static_cast<float>(ms), PictureKind::Real, !m_learns && Late(ms)});
	}
	const uint64_t number = m_shown.End();
	m_shown.Add({at, static_cast<float>(ms), kind, false});
	if (m_learns) {
		m_usual.push_back(ms);
		m_learns = m_usual.size() < USUAL_LEAST;
		return;
	}
	// A beat of two lengths by turns has two ordinary gaps: measured against the longer one.
	m_beat = BeatOf(m_usual, m_sorted);
	m_sorted.assign(m_usual.begin(), m_usual.end());
	m_longer = std::max(m_beat, Quantile(m_sorted, 0.75));
	if (Late(ms)) {
		LateOne(number, ms);
		return;
	}
	m_usual.push_back(ms);
	if (m_usual.size() > USUAL_MOST) {
		m_usual.erase(m_usual.begin());
	}
	if (m_open) {
		m_open->all++;
		m_open->ordinary++;
		if (m_open->ordinary >= 2 || m_open->late < ROW_SHARE * m_open->all) {
			Close();
		}
	}
}

void Judge::LateOne(uint64_t number, double ms) {
	const double at = m_shown[number].at;
	m_shown.SetLate(number, true);
	if (!m_open) {
		m_open        = Event {};
		m_open->from  = at - ms;
		m_open->first = number;
		m_open->usual = m_longer;
	}
	auto& e = *m_open;
	e.late++;
	e.all++;
	e.ordinary = 0;
	e.to       = at;
	e.worst    = std::max(e.worst, ms);
	e.lost += ms - m_longer;
	e.stops += ms >= STOP ? 1 : 0;

	auto& all    = m_late;
	auto& moving = m_moving; // without what is a stop by itself
	all.clear();
	moving.clear();
	for (uint64_t i = std::max(e.first, m_shown.Begin()); i <= number; i++) {
		if (m_shown[i].late) {
			all.push_back(m_shown[i].ms);
			if (m_shown[i].ms < FROZE) {
				moving.push_back(m_shown[i].ms);
			}
		}
	}
	e.even = 1;
	if (!moving.empty()) {
		m_sorted.assign(moving.begin(), moving.end());
		const double middle = Quantile(m_sorted, 0.5);
		e.even = static_cast<double>(std::count_if(moving.begin(), moving.end(), [middle](double one) { return std::abs(one - middle) <= PACE_NEAR * middle; })) / static_cast<double>(moving.size());
	}
	const bool crawls = moving.empty();
	if (e.late >= PACE_PICTURES && ((Sum(moving) >= PACE_OVER && e.even >= PACE_EVEN) || e.to - e.from >= PACE_LONGEST || crawls)) { // a new pace
		for (uint64_t i = std::max(e.first, m_shown.Begin()); i <= number; i++) {
			m_shown.SetLate(i, m_shown[i].late && m_shown[i].ms >= FROZE && !crawls); // (a stop within it is still one)
		}
		const auto& pace = crawls ? all : moving;
		m_usual.assign(pace.end() - static_cast<ptrdiff_t>(std::min(pace.size(), USUAL_MOST)), pace.end());
		if (e.told || e.stops != 0) {
			Close();
		} else {
			m_open.reset(); // nobody was told of it: the title just runs at another pace now
		}
	}
}

void Judge::Frame(double at, double ms) {
	if (!m_generates || !std::isfinite(ms) || ms < 0) {
		return;
	}
	if (m_skips_frame) {
		m_skips_frame = m_paused;
		return;
	}
	m_frames.Add({at, static_cast<float>(ms), PictureKind::Real, false});
}

double Judge::UnevenShare(const Pictures& pictures, bool generates) const {
	std::vector<double> gaps, sorted;
	for (uint64_t i = pictures.After(m_now - PAIR_OVER); i < pictures.End(); i++) {
		if (pictures[i].ms < FROZE) {
			gaps.push_back(pictures[i].ms);
		}
	}
	if (gaps.size() < PAIR_PICTURES) {
		return 0;
	}
	const double least = generates ? std::min(PAIR_LEAST, PAIR_BEATS * BeatOf(gaps, sorted)) : PAIR_LEAST;
	size_t       differ = 0;
	for (size_t i = 1; i < gaps.size(); i++) {
		const auto [low, high] = std::minmax(gaps[i], gaps[i - 1]);
		differ += high >= PAIR_TIMES * low && high - low >= least ? 1 : 0;
	}
	return static_cast<double>(differ) / static_cast<double>(gaps.size() - 1);
}

// From one real picture to the next, backwards, so that 2x gives as many generated ones as real ones and not one more or less.
void Judge::CountRate() {
	uint32_t real = 0, generated = 0, between = 0;
	double   ms = 0, step = 0;
	bool     open = false, stop = false;
	for (uint64_t i = m_shown.End(); i > m_shown.Begin() && ms < RATE_OVER && m_shown[i - 1].at > m_now - SHOWN_FOR; i--) {
		const auto& picture = m_shown[i - 1];
		if (picture.kind == PictureKind::Real) {
			if (open && !stop) {
				real++;
				generated += between;
				ms += step;
			}
			open    = true;
			stop    = false;
			step    = 0;
			between = 0;
		} else if (open) {
			between++;
		}
		if (open) {
			step += picture.ms;
			stop = stop || (picture.late && picture.ms >= FROZE);
		}
	}
	if (real == 0 || ms <= 0) {
		m_measured  = 0;
		m_generated = 0;
		m_rate.reset();
		return;
	}
	m_measured = std::min(1000.0 * real / ms, 9999.0);
	const double off   = m_rate ? std::abs(m_measured - *m_rate) : RATE_JUMP;
	const bool   jumps = off >= RATE_JUMP;
	if (off <= RATE_STEP) {
		m_off_by_one.reset();
	} else if (!m_off_by_one) {
		m_off_by_one = m_now;
	}
	if (off > RATE_STEP && (!m_rate || m_now - m_rate_at >= RATE_REST) && (jumps || m_now - *m_off_by_one > RATE_REST)) {
		m_rate    = Rounded(m_measured);
		m_rate_at = m_now;
		m_off_by_one.reset();
	}
	const double times = static_cast<double>(generated) / real, whole = std::floor(times + 0.5);
	m_generated = Rounded(*m_rate * (std::abs(times - whole) < 0.06 ? whole : times)); // (a late one at the edge does not make 2x a 1.97x)
}

// What sets the rate beside the machine, as far as it can be known.
Judge::Keeper Judge::KeepsRate(const Machine& machine) const {
	if (machine.timer && *machine.timer) {
		return Keeper::Timer;
	}
	if (!machine.vrr) {
		return Keeper::FixedRefresh;
	}
	struct Part {
		double ms = 0;
		size_t n  = 0;
	};
	std::array<Part, static_cast<size_t>(SHOWN_FOR / CLOCKED_PART)> parts {}; // the newest first
	Part                                                            whole;
	for (uint64_t i = m_frames.After(m_now - SHOWN_FOR); i < m_frames.End(); i++) {
		if (const auto& frame = m_frames[i]; !frame.late) {
			auto& part = parts[std::min(static_cast<size_t>(std::max(0.0, m_now - frame.at) / CLOCKED_PART), parts.size() - 1)];
			part.ms += frame.ms;
			part.n++;
			whole.ms += frame.ms;
			whole.n++;
		}
	}
	if (whole.ms <= 0) {
		return Keeper::TooLittle;
	}
	const double rate = 1000.0 * static_cast<double>(whole.n) / whole.ms;
	if (machine.frame_limit > 0 && rate >= AT_LIMIT * machine.frame_limit) {
		return Keeper::Limit;
	}
	if (machine.refresh_hz > 0) {
		const double step = machine.refresh_hz / std::max(1.0, std::floor(machine.refresh_hz / rate + 0.5));
		if (std::abs(rate - step) <= NEAR_STEP * step) {
			return Keeper::RefreshStep;
		}
	}
	std::vector<double> means;
	for (size_t i = 0; i < parts.size() && m_now - static_cast<double>(i) * CLOCKED_PART > std::max(0.0, m_now - SHOWN_FOR) + CLOCKED_PART - 1; i++) {
		if (parts[i].n < PART_PICTURES) {
			return Keeper::TooLittle;
		}
		means.push_back(parts[i].ms / static_cast<double>(parts[i].n));
	}
	if (!machine.timer) {
		for (size_t i = 0; i + CLOCKED_PARTS <= means.size(); i++) {
			std::vector<double> run(means.begin() + static_cast<ptrdiff_t>(i), means.begin() + static_cast<ptrdiff_t>(i + CLOCKED_PARTS));
			const auto [low, high] = std::minmax_element(run.begin(), run.end());
			const double apart     = *high - *low;
			if (apart <= CLOCKED_NEAR * Quantile(run, 0.5)) {
				return Keeper::Clocked;
			}
		}
	}
	return Keeper::Nothing;
}

// One word at a time: it stands now, stops, a slow row that goes on, uneven, what cost the most time, memory.
void Judge::JudgeTrouble(const Machine& machine) {
	const auto often = static_cast<size_t>(std::count_if(m_events.begin(), m_events.end(), [this](const Event& e) { return e.to > m_now - OFTEN_OVER && !IsRow(e) && e.worst < STOP; }));
	m_uneven.Step(UnevenShare(m_shown, m_generates) >= (m_uneven.now ? UNEVEN_OFF : UNEVEN_ON) || often >= (m_uneven.now ? OFTEN_OFF : OFTEN_ON), m_now, UNEVEN_ON_AFTER, UNEVEN_OFF_AFTER);
	if (!m_uneven.now) {
		m_uneven_from = m_now;
	}

	const auto fresh = [this](const Event& e) { return e.to > m_now - SHOWN_FOR; };
	const bool goes_on = m_open && IsRow(*m_open) && m_now - m_open->from >= PACE_OVER && m_open->even < PACE_EVEN;
	const bool open_too = m_open && (goes_on || m_open->worst >= FROZE) && fresh(*m_open);
	std::vector<Event> events;
	std::copy_if(m_events.begin(), m_events.end(), std::back_inserter(events), fresh);
	if (open_too) {
		events.push_back(*m_open);
	}
	const Trouble said  = Describe(events, false);
	const bool    stops = said.word == Word::Stops || said.word == Word::Froze;
	if (m_stands >= 1000) {
		m_trouble = {Word::Stands, 1, m_stands};
	} else if (said && (stops || goes_on || !m_uneven.now)) {
		m_trouble = said;
	} else if (m_uneven.now) {
		m_trouble = {m_generates && UnevenShare(m_frames, false) < UNEVEN_OFF ? Word::FgUneven : Word::Uneven};
	} else if ((machine.stall_percent >= STALL || machine.memory_rule) && !machine.memory_told) {
		m_trouble = {Word::MemoryShort};
	} else {
		m_trouble = {};
	}
	if (said) {
		const auto tell = [&fresh](Event& e) { e.told = e.told || (fresh(e) && (IsRow(e) || Counts(e) || e.stops != 0)); };
		std::for_each(m_events.begin(), m_events.end(), tell);
		if (open_too) {
			tell(*m_open);
		}
	}
}

void Judge::JudgeLimit(const Machine& machine) {
	double     stopped = 0;
	const auto add     = [&](const Event& e) {
        if (e.to > m_now - SHOWN_FOR && (e.stops != 0 || IsRow(e))) {
            stopped += e.to - std::max(e.from, m_now - SHOWN_FOR);
        }
	};
	std::for_each(m_events.begin(), m_events.end(), add);
	if (m_open) {
		add(*m_open);
	}
	m_fair       = stopped <= UNFAIR * std::clamp(m_now, 1.0, SHOWN_FOR) && m_stands <= 0;
	m_sees_timer = machine.timer.has_value();
	if (!m_fair || m_trouble) {
		m_limit = {};
		return;
	}
	RateLimit want = RateLimit::None;
	if (machine.gpu && machine.gpu->frame > 0 && m_now >= LIMIT_FIRST) {
		const auto&  gpu    = *machine.gpu;
		const double either = gpu.either.value_or(std::min(gpu.frame, gpu.graphics + gpu.compute.value_or(gpu.frame))) / gpu.frame; // (their sum is the most that it can be)
		const Keeper keeper = KeepsRate(machine);
		const bool   known  = keeper == Keeper::Timer || keeper == Keeper::FixedRefresh || keeper == Keeper::Limit || keeper == Keeper::RefreshStep;
		// A GPU at work all the time leaves none, however even the frames are; an idle one may be idle because the title sleeps.
		if (!known && gpu.waits && gpu.graphics / gpu.frame >= (m_limit.now == RateLimit::Gpu ? GPU_OFF : GPU_ON) && *gpu.waits / gpu.frame <= GPU_WAITS) {
			want = RateLimit::Gpu;
		} else if (keeper == Keeper::Nothing && either <= (m_limit.now == RateLimit::Cpu ? CPU_OFF : CPU_ON) && machine.busiest_thread >= CPU_THREAD) {
			want = RateLimit::Cpu;
		}
	}
	m_limit.Step(want, m_now, LIMIT_AFTER, LIMIT_AFTER);
}

void Judge::JudgeLink(const Machine& machine) {
	if (m_paused && m_link && machine.link) { // (no picture of the title's comes that could tell a delay)
		return;
	}
	m_link.reset();
	if (const auto& link = machine.link) {
		m_link.emplace(LinkWord {link->total_ms > 0 ? Text("%d ms", Rounded(link->total_ms)) : "on", link->dropped != 0 ? Text("%u lost/s", link->dropped) : "", link->dropped != 0 && link->headset && !m_trouble});
	}
}

void Judge::Tick(double now, const Machine& machine) {
	if (m_paused) {
		JudgeLink(machine);
		return;
	}
	m_now    = now;
	m_stands = 0;
	if (m_last_at >= 0) {
		const double since = now - m_last_at;
		m_stands           = !m_paused && !m_skips_shown && since >= FROZE && since >= LATE_TIMES * m_longer ? since : 0;
		CountRate();
	}
	JudgeTrouble(machine);
	JudgeLimit(machine);
	JudgeLink(machine);
}

std::vector<Told> Judge::List() const {
	struct Group {
		std::vector<Event> events;
		double             to = 0;
	};
	std::vector<Group> groups;
	const auto         add = [&groups](const Event& e) {
        if (!e.told) {
            return;
        }
        if (groups.empty() || e.from - groups.back().to >= JOINED) {
            groups.emplace_back();
        }
        groups.back().events.push_back(e);
        groups.back().to = e.to;
	};
	std::for_each(m_events.begin(), m_events.end(), add);
	if (m_open) {
		add(*m_open);
	}
	std::vector<Told> list;
	for (size_t i = groups.size(); i > 0 && list.size() < 3; i--) {
		const auto& group = groups[i - 1];
		list.push_back({Describe(group.events, true), group.to, group.to > m_now - SHOWN_FOR});
	}
	return list;
}

Judge::Gaps Judge::UnevenGaps() const {
	std::vector<double> real, generated;
	for (uint64_t i = m_shown.After(std::max(m_now - SHOWN_FOR, m_uneven_from - PAIR_OVER)); i < m_shown.End(); i++) {
		(m_shown[i].kind == PictureKind::Real ? real : generated).push_back(m_shown[i].ms);
	}
	return {real.empty() ? 0.0 : Quantile(real, 0.5), generated.empty() ? 0.0 : Quantile(generated, 0.5)};
}

Warn Heat::Step(const std::optional<Limits>& limits, std::optional<double> celsius, std::optional<double> mhz, std::optional<double> busy_percent) {
	if (!limits || limits->throttles <= 0 || !celsius) {
		m_over = m_near = false;
		return Warn::None;
	}
	if (*celsius > limits->throttles) {
		m_over = true;
	} else if (*celsius < limits->recovers) {
		m_over = false;
	}
	m_near = *celsius >= limits->throttles - (m_near ? HEAT_HELD : HEAT_NEAR);
	const bool lowered = m_over && limits->most_mhz > 0 && mhz && *mhz < limits->most_mhz - HEAT_CLOCK && busy_percent && *busy_percent >= HEAT_WORK;
	return lowered ? Warn::Hot : m_near ? Warn::Near : Warn::None;
}

Warn MemoryWarn(const Machine& machine) {
	return machine.stall_percent >= STALL ? Warn::Hot : machine.memory_rule || machine.memory_told ? Warn::Near : Warn::None;
}

std::vector<Part> TailParts(const Running& running) {
	std::vector<Part> parts;
	const auto        add = [&parts](const Feature& f, const std::string& own, const std::string& in_a_state, bool upscaler) {
        const std::string why = f.reason.empty() ? "" : ": " + f.reason;
        if (f.name.empty()) {
            return;
        }
        switch (f.state) {
            case State::AsAsked: parts.push_back({own, false, upscaler}); break;
            case State::Starts: parts.push_back({in_a_state + " starts", true, upscaler}); break;
            case State::Paused: parts.push_back({in_a_state + " paused" + why, true, upscaler}); break;
            case State::Off: parts.push_back({in_a_state + " off" + why, true, upscaler}); break;
            case State::NotNeeded: parts.push_back({in_a_state + " not needed", false, upscaler}); break; // (nothing is wrong: the game fills the limit by itself)
            case State::Instead: parts.push_back({f.instead + ", not " + f.name, true, upscaler}); break;
        }
	};
	add(running.upscaler, running.upscaler.name, running.upscaler.name, true);
	add(running.frame_generation, "FG " + running.frame_generation.name, "FG", false);
	if (std::any_of(parts.begin(), parts.end(), [](const Part& p) { return p.differs; })) {
		std::erase_if(parts, [](const Part& p) { return !p.differs; });
	}
	return parts;
}

const char* LevelKey(Level level) {
	constexpr const char* KEYS[] = {"off", "fps", "line", "bar", "panel", "full"};
	return KEYS[static_cast<size_t>(level)];
}

const char* PositionKey(Position position) {
	constexpr const char* KEYS[] = {"top_left", "top_center", "top_right", "bottom_right", "bottom_center", "bottom_left", "left_hand", "right_hand", "left_sleeve", "right_sleeve"};
	static_assert(std::size(KEYS) == VR_POSITIONS);
	return KEYS[static_cast<size_t>(position)];
}

std::optional<Position> VrPositionOfKey(const char* key) {
	for (int i = 0; key != nullptr && i < VR_POSITIONS; i++) {
		if (std::string_view(key) == PositionKey(static_cast<Position>(i))) {
			return static_cast<Position>(i);
		}
	}
	return std::nullopt;
}

Position PositionOfKey(const char* key) {
	const auto position = VrPositionOfKey(key);
	return position && !OnArm(*position) ? *position : Position::TopLeft;
}

int ScaleOfKey(const char* key) {
	for (const int percent: SCALES) {
		if (key != nullptr && std::to_string(percent) == key) {
			return percent;
		}
	}
	return 100;
}

int LevelOfKey(const char* key) {
	for (int i = 0; key != nullptr && i <= static_cast<int>(Level::Full); i++) {
		if (std::string_view(key) == LevelKey(static_cast<Level>(i))) {
			return i;
		}
	}
	return -1;
}

} // namespace Libs::Graphics::OverlayRules
