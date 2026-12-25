// Frame generation at fixed 2x: what follows a flip (doubleCadence.h) and when (realFramePace.h).
#include "graphics/picture/framegen/doubleCadence.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "picture/check.h"

#include <algorithm>
#include <cmath>
#include <random>

using Picture::FrameGen::DoubleCadence;
using Picture::FrameGen::RealFramePace;
using Next = DoubleCadence::Next;

namespace {
constexpr double kStart = 1000.0;
bool Near(double a, double b) {
	return std::abs(a - b) < 1e-9;
}
// Flips `interval` apart, each generated picture done `latency` after its flip and its real frame shown when it is due.
double Settle(RealFramePace& p, double interval, double latency, int flips) {
	double now = kStart;
	for (int i = 0; i < flips; i++) {
		now += interval;
		p.Flip(now, 0);
		p.Generated(true);
		p.Done(now + latency, true);
		p.Taken(now + latency + p.Wait(), false);
	}
	return now;
}

// As the presenter paced it before this module existed (swapchain.cpp: TryMakoFrameGen, PendingFrameIn, PresentPendingReal), its text kept for
// the comparison.
struct Old {
	double fg_real_wait = 0, fg_gen_ready = 0, mako_interval = 0, mako_last_real = 0, fg_flip_t = 0, mako_latency = 0, mako_lead = 0, mako_min_wait = 0.0084;
	double pace_due = 0;

	void Flip(double now) {
		const double gap = now - mako_last_real;
		mako_interval    = mako_last_real == 0 || gap > 0.25 ? 0 : mako_interval == 0 ? gap : 0.8 * mako_interval + 0.2 * gap;
		if (mako_interval == 0) mako_latency = 0;
		mako_last_real = now;
		fg_flip_t      = now;
	}
	void Generated(bool paced) {
		fg_real_wait = paced ? std::clamp(mako_interval * 0.5, mako_min_wait, 0.05) : 0; // (it was 0 too without an interval, until 2026-12-23)
		fg_gen_ready = 0;
	}
	void Done(double now, int mode) {
		fg_gen_ready         = now;
		const double latency = now - fg_flip_t;
		if (mode == 2 && mako_latency > 0 && mako_interval > 0) {
			fg_real_wait = std::clamp((mako_interval + mako_latency - latency) * 0.5, mako_min_wait, 0.05);
		}
		if (latency > 0 && latency < 0.1) {
			mako_latency = mako_latency == 0 ? latency : 0.9 * mako_latency + 0.1 * latency;
		}
	}
	double In(double now, bool lead) const { return fg_gen_ready + fg_real_wait - (lead ? mako_lead : 0.0) - now; }
	bool   Take(double now, bool with_lead) {
		pace_due           = fg_gen_ready != 0 && fg_real_wait != 0 ? fg_gen_ready + fg_real_wait : 0;
		const double lead    = with_lead ? mako_lead : 0.0;
		const bool   on_time = fg_gen_ready != 0 && now >= fg_gen_ready + fg_real_wait - lead - 0.0005;
		fg_real_wait         = 0;
		return on_time;
	}
	void Shown(double done, bool lead, bool on_time) {
		if (lead && on_time && pace_due != 0 && done - pace_due <= 0.01) mako_lead = std::clamp(mako_lead + 0.1 * (done - pace_due), 0.0, 0.002);
	}
	bool Shortest(double min_frame) {
		const double w       = std::clamp(min_frame + 0.0001, 0.004, 0.025);
		const bool   changed = w != mako_min_wait;
		mako_min_wait        = w;
		return changed;
	}
};
} // namespace

PICTURE_TEST(DoubleCadenceOrder) {
	DoubleCadence c;
	CHECK(c.Take(true) == Next::Nothing && !c.HoldsReal());
	c.Generated();
	CHECK(c.HoldsReal() && c.Take(true) == Next::Real && !c.HoldsReal() && c.Take(true) == Next::Nothing); // once
	c.Unpaired();
	CHECK(!c.HoldsReal() && c.Take(true) == Next::Again && c.Take(true) == Next::Nothing);
	c.Unpaired();
	CHECK(c.Take(false) == Next::Nothing && c.Take(true) == Next::Nothing); // the screen was cleared meanwhile: not later either
	c.Generated();
	CHECK(c.Take(false) == Next::Real); // it needs nothing on screen
	c.Generated();
	c.RealGone();
	CHECK(!c.HoldsReal() && c.Take(true) == Next::Nothing);
	c.Unpaired();
	c.RealGone(); // there was none
	CHECK(c.Take(true) == Next::Again);
}

PICTURE_TEST(DoubleCadenceGivesTheRateBack) { // a generator that makes nothing does not keep the game at half the refresh rate
	DoubleCadence c;
	const auto    held = [&c] { // of the next 100 flips
		int n = 0;
		for (int i = 0; i < 100; i++) {
			c.Unpaired();
			n += c.Take(true) == Next::Again ? 1 : 0;
		}
		return n;
	};
	CHECK(held() == DoubleCadence::kHeldBack && held() == 0);
	c.Generated(); // it works again
	CHECK(c.Take(true) == Next::Real && held() == DoubleCadence::kHeldBack);
}

PICTURE_TEST(RealFramePaceHalfway) {
	RealFramePace p;
	p.Flip(kStart, 0);
	p.Generated(true);
	CHECK(p.Wait() == p.ShortestWait()); // one flip is no interval yet: as soon as the display can
	p.Flip(kStart + 0.03, 0);
	p.Generated(false);
	CHECK(!p.Paced()); // not asked for
	p.Generated(true);
	CHECK(p.Paced() && Near(p.Wait(), 0.015) && !p.IsDone());
	p.Done(kStart + 0.04, false);
	CHECK(p.IsDone() && Near(p.In(kStart + 0.045, false), 0.010));
	p.Flip(kStart + 0.03 + 0.04, 0); // (of the first few frames the mean)
	CHECK(Near(p.Interval(), 0.035));
}

PICTURE_TEST(RealFramePaceMidway) { // to the next generated picture as predicted, whatever this one took
	RealFramePace p;
	const double  last = Settle(p, 0.03, 0.006, 200);
	CHECK(Near(p.Interval(), 0.03) && Near(p.Latency(), 0.006));
	p.Flip(last + 0.03, 0);
	p.Generated(true);
	p.Done(last + 0.03 + 0.010, true); // 4 ms later than usual; the next is expected at last + 0.066
	CHECK(Near(p.In(last + 0.040, false), 0.013));
	CHECK(Near(p.Latency(), 0.9 * 0.006 + 0.1 * 0.010));
	p.Flip(last + 0.06, 0);
	p.Generated(true);
	p.Done(last + 0.06 + 0.2, true); // a hang says nothing about the usual latency
	CHECK(Near(p.Latency(), 0.9 * 0.006 + 0.1 * 0.010) && Near(p.Wait(), p.ShortestWait()));
}

PICTURE_TEST(RealFramePaceBounds) {
	RealFramePace p;
	CHECK(p.ShortestWait() == 0.0084);
	Settle(p, 0.008, 0.001, 3);
	p.Generated(true);
	CHECK(p.Wait() == 0.0084);
	CHECK(p.SetShortestFrame(1.0 / 144) && Near(p.ShortestWait(), 1.0 / 144 + 0.0001) && !p.SetShortestFrame(1.0 / 144)); // said once
	CHECK(p.SetShortestFrame(0.001) && p.ShortestWait() == 0.004 && p.SetShortestFrame(0.1) && p.ShortestWait() == 0.025);
	RealFramePace slow;
	Settle(slow, 0.2, 0.001, 3);
	slow.Generated(true);
	CHECK(slow.Wait() == 0.05);
	CHECK(!slow.LateFlip());
	slow.Flip(kStart + 0.6 + 0.26, 0); // a pause: that frame is late, the interval is what it was
	CHECK(slow.LateFlip() && slow.Interval() > 0.19);
}

PICTURE_TEST(RealFramePaceLead) {
	RealFramePace p;
	double        now = Settle(p, 0.03, 0.006, 5);
	const auto    one = [&](double late, double early) { // a frame shown `late` after its time, taken `early` before it
		now += 0.03;
		p.Flip(now, 0);
		p.Generated(true);
		p.Done(now + 0.006, true);
		const double due     = now + 0.006 + p.Wait();
		const bool   on_time = p.Taken(due - early, true);
		CHECK(!p.Paced()); // it waits no more
		if (on_time) p.Shown(due + late);
		return on_time;
	};
	CHECK(one(0.001, 0) && Near(p.Lead(), 0.0001));
	CHECK(one(0.001, 0.0005) && Near(p.Lead(), 0.0002)); // half a millisecond early counts as on time
	CHECK(!one(0.001, 0.0008) && Near(p.Lead(), 0.0002)); // the next flip came first: nothing learned
	const double before = p.Lead();
	CHECK(one(0.02, 0) && p.Lead() == before); // a new swapchain, a stall
	for (int i = 0; i < 100; i++) one(0.009, 0);
	CHECK(p.Lead() == 0.002);
	CHECK(one(0, 0.0024) && !one(0, 0.0026)); // the lead counts for being on time
	p.Another(); // other frames: the first one tells it at once
	CHECK(p.Lead() == 0 && one(0.0015, 0) && Near(p.Lead(), 0.0015) && one(0.0005, 0) && Near(p.Lead(), 0.0015 + 0.1 * (0.0005 - 0)));
	for (int i = 0; i < 100; i++) one(-0.001, 0);
	CHECK(p.Lead() == 0);
	p.Flip(now + 0.03, 0);
	p.Generated(true);
	CHECK(!p.Taken(now + 5, true)); // never seen done
}

PICTURE_TEST(RealFramePaceAsBefore) { // against the old text, over any order of events
	for (unsigned seed = 0; seed < 300; seed++) {
		std::mt19937  random(seed);
		RealFramePace p;
		Old           old;
		double        now = kStart;
		const bool    lead = random() % 4 != 0;
		const int     mode = static_cast<int>(random() % 3);
		const double  usual = std::initializer_list<double> {0.008, 0.016, 0.021, 0.033, 0.15}.begin()[random() % 5];
		for (int i = 0; i < 500; i++) {
			now += usual * 0.25 * (random() % 1000 / 500.0) + (random() % 100 == 0 ? 0.3 : 0.0);
			switch (random() % 7) {
				case 0:
				case 1:
					p.Flip(now, 0);
					old.Flip(now);
					old.mako_interval = p.Interval(); // (a late frame does not count in it any more: lateFrame.h, tested by itself)
					old.mako_latency  = p.Latency();
					if (random() % 8 != 0) {
						p.Generated(mode != 0);
						old.Generated(mode != 0);
					}
					break;
				case 2:
				case 3:
					if (p.Paced() && !p.IsDone()) {
						p.Done(now, mode == 2);
						old.Done(now, mode);
					}
					break;
				case 4:
				case 5:
					if (p.Paced()) {
						const bool on_time = p.Taken(now, lead);
						CHECK(on_time == old.Take(now, lead));
						now += random() % 1000 * 3e-6;
						if (lead && on_time) p.Shown(now);
						old.Shown(now, lead, on_time);
					}
					break;
				default:
					if (random() % 10 == 0) {
						const double shortest = random() % 300 * 1e-4;
						CHECK(p.SetShortestFrame(shortest) == old.Shortest(shortest));
					}
			}
			CHECK(p.Paced() == (old.fg_real_wait != 0) && p.IsDone() == (old.fg_gen_ready != 0) && p.Wait() == old.fg_real_wait);
			CHECK(p.In(now, lead) == old.In(now, lead) && p.Interval() == old.mako_interval && p.Latency() == old.mako_latency && p.Lead() == old.mako_lead);
		}
	}
}

PICTURE_TEST(DoubleCadenceAsBefore) { // the old two variables, in every order the presenter can call: a flip comes after Take
	std::mt19937  random(7);
	DoubleCadence c;
	bool          fg_real = false, fg_repeat = false;
	int           in_a_row = 0; // (the old ones never gave up)
	for (int i = 0; i < 20000; i++) {
		const bool on_screen = random() % 3 != 0;
		if (random() % 5 == 0) { // the main layer is cleared or replaced
			c.RealGone();
			fg_real = false;
		}
		Next expected = Next::Nothing;
		if (fg_real) {
			expected = Next::Real;
			fg_real  = false;
		} else {
			expected  = fg_repeat && on_screen ? Next::Again : Next::Nothing;
			fg_repeat = false;
		}
		CHECK(c.Take(on_screen) == expected && !c.HoldsReal());
		switch (random() % 3) {
			case 0:
				c.Generated();
				fg_real  = true;
				in_a_row = 0;
				break;
			case 1:
				c.Unpaired();
				fg_repeat = in_a_row++ < DoubleCadence::kHeldBack;
				break;
			default: break;
		}
		CHECK(c.HoldsReal() == fg_real);
	}
}
