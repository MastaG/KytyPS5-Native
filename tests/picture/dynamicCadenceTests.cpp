#include "graphics/picture/framegen/dynamicCadence.h"
#include "picture/check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <vector>

using Picture::FrameGen::DynamicCadence;
using Shows = DynamicCadence::Shows;

namespace {
constexpr double kStart = 1000.0;

// A display of `hz` and a game whose frames come `late` seconds after each multiple of its interval. What every vblank shows.
struct Shown {
	Shows  what;
	double content = 0; // the content time of the picture that goes to the display
};
std::vector<Shown> Play(DynamicCadence& c, double hz, double fps, int vblanks, bool smooth, double late = 0.001) {
	std::vector<Shown> out;
	int                frame = 0;
	for (int v = 1; v <= vblanks; v++) {
		const double now = kStart + v / hz;
		for (; kStart + frame / fps + late < now; frame++) c.Arrived(kStart + frame / fps + late);
		c.Vblank(now);
		const Shows s = c.Now(smooth);
		out.push_back({s, s.generate ? s.generated_time : s.real_time});
	}
	return out;
}
bool Near(double a, double b, double by = 1e-4) {
	return std::abs(a - b) < by;
}

// As the presenter decided it before this module existed (swapchain.cpp, EnqueueDynamic and DynamicTick), its text kept for the comparison.
struct Old {
	struct FgReal {
		uint64_t tick = 0;
		double   time = 0;
	};
	std::deque<FgReal>   fg_reals;
	std::deque<uint64_t> fg_gaps;
	uint64_t             fg_tick    = 0;
	double               dyn_tick_t = 0, dyn_period = 0, dyn_interval = 0, dyn_prev_raw = 0, dyn_latency = 1.0;
	std::deque<double>   dyn_need;

	size_t Enqueue(double now) {
		FgReal       r {fg_tick + 1, 0};
		const double raw  = dyn_period > 0 && dyn_tick_t > 0 ? static_cast<double>(fg_tick) + std::clamp((now - dyn_tick_t) / dyn_period, 0.0, 1.0)
		                                                     : static_cast<double>(fg_tick + 1);
		const double step = raw - dyn_prev_raw;
		if (fg_reals.empty() || step <= 0 || step > 6.0) {
			r.time       = raw;
			dyn_interval = 0;
		} else {
			dyn_interval      = dyn_interval <= 0 ? step : dyn_interval + 0.1 * (step - dyn_interval);
			const double pred = fg_reals.back().time + dyn_interval;
			r.time            = std::max(fg_reals.back().time + 0.25, pred + 0.25 * (raw - pred));
			dyn_need.push_back(static_cast<double>(r.tick) - fg_reals.back().time - 1.0);
			while (dyn_need.size() > 16) dyn_need.pop_front();
		}
		dyn_prev_raw = raw;
		if (!fg_reals.empty()) {
			fg_gaps.push_back(std::max<uint64_t>(1, r.tick - fg_reals.back().tick));
			while (fg_gaps.size() > 8) fg_gaps.pop_front();
		}
		fg_reals.push_back(r);
		size_t dropped = 0;
		while (fg_reals.size() > 4) {
			fg_reals.pop_front();
			dropped++;
		}
		return dropped;
	}
	void Tick(double tick_now) {
		fg_tick++;
		if (dyn_tick_t > 0) {
			if (const double dt = tick_now - dyn_tick_t; dt > 0.002 && dt < 0.1) dyn_period = dyn_period <= 0 ? dt : dyn_period + 0.05 * (dt - dyn_period);
		}
		dyn_tick_t = tick_now;
	}
	Shows Show(bool smooth) {
		Shows    s;
		uint64_t gap = 1;
		for (const uint64_t g: fg_gaps) gap = std::max(gap, g);
		gap        = std::min<uint64_t>(gap, 4);
		double tau = static_cast<double>(fg_tick - (gap - 1));
		if (smooth) {
			double want = 1.0;
			for (const double d: dyn_need) want = std::max(want, d);
			want = std::min({want, 4.0, std::max({1.0, dyn_interval + 0.1, 0.5 * dyn_interval + 1})}); // (this limit and the quicker way back since 2026-12-23)
			dyn_latency += std::clamp(want - dyn_latency, std::clamp(0.1 * (want - dyn_latency), -0.15, -0.02), 0.5);
			tau = static_cast<double>(fg_tick) - dyn_latency;
		}
		const auto when = [smooth](const FgReal& r) { return smooth ? r.time : static_cast<double>(r.tick); };
		size_t     a    = 0;
		for (size_t i = 0; i < fg_reals.size(); i++) {
			if (when(fg_reals[i]) <= tau) a = i;
		}
		s.passed = a;
		while (a > 0) {
			fg_reals.pop_front();
			a--;
		}
		const FgReal& A       = fg_reals[0];
		const FgReal* B       = fg_reals.size() >= 2 ? &fg_reals[1] : nullptr;
		const double  ta      = when(A), tb = B != nullptr ? when(*B) : ta;
		const bool    between = B != nullptr && tau > ta && tb > ta;
		const float   phase   = between ? static_cast<float>(std::min(1.0, (tau - ta) / (tb - ta))) : 0.0f;
		s.between             = between;
		s.phase               = phase;
		s.generate            = between && phase > 0.08f && phase < 0.92f;
		s.second              = !(!between || phase < 0.5f);
		s.real_time           = s.second ? B->time : A.time;
		if (between) {
			s.apart          = B->tick - A.tick;
			s.generated_time = A.time + static_cast<double>(phase) * (B->time - A.time);
		}
		return s;
	}
	void Flush() {
		fg_reals.clear();
		fg_gaps.clear();
		dyn_need.clear();
		dyn_interval = 0;
	}
};
bool Same(const Shows& a, const Shows& b) { // to the bit, but for the smoothed times, which are for the log
	return a.passed == b.passed && a.between == b.between && a.phase == b.phase && a.generate == b.generate && a.second == b.second && a.apart == b.apart;
}
} // namespace

PICTURE_TEST(DynamicCadenceEveryFrameShown) { // 60 on 60: nothing to generate, each frame on one vblank
	for (const bool smooth: {false, true}) {
		DynamicCadence c;
		const auto     shown = Play(c, 60, 60, 200, smooth);
		for (size_t i = 100; i < shown.size(); i++) {
			CHECK(!shown[i].what.generate && Near(shown[i].content - shown[i - 1].content, 1.0));
		}
	}
}

PICTURE_TEST(DynamicCadenceTickClock) {
	DynamicCadence half;
	auto           shown = Play(half, 60, 30, 60, false);
	for (size_t i = 20; i < 60; i += 2) { // 2x: the real frame, then the middle
		const auto& real      = shown[i].what.between ? shown[i + 1].what : shown[i].what;
		const auto& generated = shown[i].what.between ? shown[i].what : shown[i + 1].what;
		CHECK(!real.between && !real.generate && !real.second);
		CHECK(generated.generate && generated.phase == 0.5f && generated.apart == 2 && generated.second); // (exactly between: the later one)
	}
	DynamicCadence third;
	shown = Play(third, 60, 20, 90, false);
	for (size_t i = 60; i < 87; i++) {
		const auto& s = shown[i].what;
		CHECK(!s.between || (s.generate && s.apart == 3 && (s.phase == static_cast<float>(1.0 / 3) || s.phase == static_cast<float>(2.0 / 3))));
		CHECK(s.between == shown[i + 3].what.between && s.phase == shown[i + 3].what.phase); // two generated for each real one
	}
}

PICTURE_TEST(DynamicCadenceSmoothMotion) { // a little under half the refresh rate: where the tick clock stumbles
	const auto steps = [](bool smooth) {
		DynamicCadence      c;
		const auto          shown = Play(c, 60, 29, 1200, smooth);
		std::vector<double> out;
		for (size_t i = 600; i < shown.size(); i++) out.push_back(shown[i].content - shown[i - 1].content);
		return out;
	};
	for (const double s: steps(true)) CHECK(s > 0.8 && s < 1.2);
	const auto tick = steps(false);
	CHECK(std::ranges::count_if(tick, [](double s) { return s < 0.5; }) > 5 && std::ranges::count_if(tick, [](double s) { return s > 1.5; }) > 5);
}

// Every real frame once, on the vblank nearest to its time, and generated ones only on the vblanks between.
PICTURE_TEST(DynamicCadenceEveryRealFrame) {
	for (const double fps: {18.0, 24.0, 28.8, 30.0, 36.2, 40.0, 45.0, 52.0, 60.0}) {
		for (const double jitter: {0.0, 0.004}) {
			DynamicCadence    c;
			int               frame = 0, reals = 0, generated = 0, nothing = 0, back = 0;
			double            before = 0, most = 0;
			for (int v = 1; v <= 1800; v++) {
				const double now  = kStart + v / 60.0;
				const auto   came = [&](int f) { return kStart + f / fps + 0.001 + jitter * (static_cast<double>((f * 7919) % 101) / 100); };
				for (; came(frame) < now; frame++) c.Arrived(came(frame));
				c.Vblank(now);
				const Shows  s       = c.Now(true, true);
				const double content = s.generate ? s.generated_time : s.real_time;
				if (v < 300) {
					before = content;
					continue;
				}
				CHECK(!s.generate || (s.phase > 0 && s.phase < 1));
				back += content < before - 1e-9 ? 1 : 0;
				if (content <= before + 1e-9) nothing++;
				else (s.generate ? generated : reals)++;
				most   = std::max(most, content - before);
				before = content;
			}
			if (std::getenv("TABLE") != nullptr) std::printf("%.1f fps, jitter %.0f ms: %d real, %d generated, %d nothing new of 1501; longest step %.2f vblanks\n", fps, jitter * 1e3, reals, generated, nothing, most);
			CHECK(back == 0 && reals > 0.985 * 1501 * std::min(fps, 60.0) / 60); // (all but one or two)
			CHECK(nothing <= 25 && generated < 1501 * (1 - fps / 60) + 20);
			CHECK(most < 60 / std::max(fps, 30.0) + 0.6); // no longer than from one frame to the next
		}
	}
}

PICTURE_TEST(DynamicCadenceQueue) {
	DynamicCadence c;
	c.Vblank(kStart);
	for (int i = 0; i < 4; i++) CHECK(c.Arrived(kStart + 0.001 * i) == 0);
	CHECK(c.Arrived(kStart + 0.005) == 1 && c.Arrived(kStart + 0.006) == 1); // a stall: four wait, no more
	c.Vblank(kStart + 1);                                                    // (and nothing was shown meanwhile)
	c.Vblank(kStart + 1.016);
	const Shows s = c.Now(false);
	CHECK(s.passed == 3 && !s.between); // the newest at or before the moment
	c.Clear();
	CHECK(c.Arrived(kStart + 2) == 0);
	CHECK(c.Now(false).passed == 0); // the only one, though its time is still to come
}

PICTURE_TEST(DynamicCadenceLatency) {
	// From 60 to 20 frames a second: the latency grows by at most half a vblank a vblank, so the shown moment never goes back.
	DynamicCadence d;
	double         now = kStart, content = -10;
	for (int v = 0; v < 240; v++) {
		now += 1.0 / 60;
		if (v < 100 || v % 3 == 0) d.Arrived(now - 0.002);
		d.Vblank(now);
		const Shows  s = d.Now(true);
		const double t = s.generate ? s.generated_time : s.real_time;
		CHECK(v < 3 || t >= content - 1e-9);
		content = t;
	}
	// ... and back to 60: it falls by 0.02 a vblank, so the content runs that much faster for a while, never more.
	double fastest = 0;
	for (int v = 0; v < 60; v++) {
		now += 1.0 / 60;
		d.Arrived(now - 0.002);
		d.Vblank(now);
		const Shows  s = d.Now(true);
		const double t = s.generate ? s.generated_time : s.real_time;
		if (v > 30 && s.generate) fastest = std::max(fastest, t - content);
		content = t;
	}
	CHECK(fastest < 1.5);
}

// A stall of 240 ms on a 60 Hz display, then the 14 vblanks that were missed, told 2.5 ms apart. Period() is far too short for a while; what a lasting decision
// is taken on is not, and it is not known before there are enough vblanks.
PICTURE_TEST(DynamicCadenceSettledPeriodOutlastsAStall) {
	constexpr double kVblank = 1.0 / 60;
	DynamicCadence   c;
	double           now = kStart;
	for (size_t v = 0; v < DynamicCadence::kSettled; v++) c.Vblank(now += kVblank);
	CHECK(c.SettledPeriod() == 0);
	c.Vblank(now += kVblank);
	CHECK(Near(c.SettledPeriod(), kVblank));
	c.Vblank(now += 0.240);
	for (int v = 0; v < 14; v++) c.Vblank(now += 0.0025);
	CHECK(kVblank > 1.1 * c.Period());
	CHECK(Near(c.SettledPeriod(), kVblank));
}

// Against the old text, with the tick clock, over displays and even games (the smooth one learns the interval another way since
// 2026-12-23, lateFrame.h; what it has to do is in the cases above).
PICTURE_TEST(DynamicCadenceAsBefore) {
	for (unsigned seed = 0; seed < 400; seed++) {
		std::mt19937   random(seed);
		const auto     pick = [&](std::initializer_list<double> of) { return *(of.begin() + random() % of.size()); };
		DynamicCadence c;
		Old            old;
		const double   refresh = 1.0 / pick({60, 120, 90}), interval = 1.0 / pick({120, 60, 47, 45, 30, 29, 24});
		const double   jitter = pick({0, 0.05}), wobble = pick({0, 0.1});
		const bool     smooth = false;
		double         now = kStart, next = now;
		size_t         waiting = 0;
		for (int v = 0; v < 700; v++) {
			now += refresh * (1.0 + wobble * (random() % 1000 / 1000.0));
			while (next < now) {
				CHECK(c.Arrived(next) == old.Enqueue(next));
				waiting = std::min<size_t>(waiting + 1, DynamicCadence::kQueue);
				next    = std::max(next + interval * (1.0 + jitter * (random() % 2001 / 1000.0 - 1.0)), now - 8 * interval);
			}
			c.Vblank(now);
			old.Tick(now);
			if (random() % 200 == 0) {
				c.Clear();
				old.Flush();
				waiting = 0;
			}
			if (waiting == 0) continue;
			const Shows s = c.Now(smooth);
			const Shows was = old.Show(smooth);
			CHECK(Same(s, was));
			waiting -= s.passed;
			CHECK(waiting >= 1);
		}
	}
}
