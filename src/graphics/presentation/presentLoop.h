// How VideoOut's present thread gets from one vblank of the title to the next, and what it does at one: which picture goes out in between, and in what
// order pictures and flips are taken. Without a queue, a clock or a display of its own, so that the tests of the pacing (tests/presenterWorld.h) play
// this loop and not one like it.
//
// `Pictures` is Graphics::Presenter, or whatever has its functions for the pictures of frame generation.
#pragma once
#include "graphics/presentation/displayVblank.h"
#include "graphics/presentation/fixedVblank.h"
#include "graphics/presentation/vrr.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace Libs::VideoOut {

// A fixed rate: until the vblank. `left`: the time to it, asked again after every step. Pictures that wait for a refresh in between go out at it.
// `early`: one refresh before the vblank `show_early` is called once (EarlyFrame), unless that moment had passed when the wait began. `sleep`: at most so
// long; false: the thread is to end.
template <class Pictures, class Left, class ShowEarly, class Sleep>
void WaitForFixedVblank(Pictures& pictures, const Left& left, std::chrono::nanoseconds refresh, bool early, const ShowEarly& show_early, const Sleep& sleep) {
	using std::chrono::nanoseconds;
	for (nanoseconds l = left(); l.count() > 0; l = left()) {
		if (early && l <= refresh) {
			early = false;
			if (refresh - l < std::chrono::milliseconds(1)) show_early();
			continue;
		}
		const double in = pictures.PendingSlotIn();
		if (in <= 0) {
			(void)pictures.PresentPendingFrame();
			continue;
		}
		const std::chrono::duration<double> until(std::min(in, 1.0));
		if (!sleep(std::min(early ? l - refresh : l, std::chrono::duration_cast<nanoseconds>(until)))) return;
	}
}

// What the pictures are to know of the vblank at `now`, one every `period` seconds, on a display that takes `pictures_hz` pictures a second (Vrr::PictureHz).
// `refreshes`: Vrr::RefreshesPerVblank. `display`: its own vblanks, null where nobody needs them or can read them. `by_display`: Vrr::ByDisplay.
inline FixedVblank VblankAt(double now, double period, int refreshes, double pictures_hz, const DisplayVblank::Reading* display, bool by_display) {
	FixedVblank at {.refreshes = static_cast<double>(refreshes)};
	if (display != nullptr) at.lead = DisplayVblank::Before(now, period, *display);
	if (!by_display) return at;
	at.shortest = pictures_hz > 0 ? 1 / pictures_hz : 0;
	if (display == nullptr) return at;
	if (const auto beside = DisplayVblank::BesideOf(now, period, *display, pictures_hz); beside.refreshes > 0) {
		at.refreshes = beside.refreshes;
		at.lead      = beside.lead;
		at.refresh   = display->period;
	}
	return at;
}

// ... and at it. `flip` takes the flip that is due and says whether there was one. True: a picture went out.
// Frame generation at 2x: the flip is taken, after what is left of the last one was shown, and its pictures go out at the refreshes the pacing chose
// (KYTY_FRAMEGEN_PACE=0: a waiting real frame comes first, and the flip at the next vblank, so the title runs at half the refresh rate). At the dynamic
// cadence a flip only queued its frame, and the picture of this vblank goes out here.
template <class Pictures, class Flip>
[[nodiscard]] bool AtFixedVblank(Pictures& pictures, const FixedVblank& at, const Flip& flip) {
	if (pictures.FixedRefresh(at)) return true;
	bool presented = flip();
	presented      = pictures.FrameGenTick() || presented;
	return presented || pictures.PresentPendingFrame();
}

// With VRR: until the vblank after the one at `last`, which comes for a flip that is due, or a period later (Vrr::NextVblank). All in seconds.
struct VrrFlip {
	double due     = std::numeric_limits<double>::infinity(); // when the next one that is ready may be shown; infinite: none is
	bool   pending = false;                                   // there is one at all
};
struct VrrVblank {
	double at = 0, scheduled = 0;
	bool   for_flip = false;
	bool   vblank   = true;  // false: a flip between two steady vblanks, which is none of them
	bool   steady   = false; // Vrr::Timing::steady: `scheduled` is what the next vblank is counted from
};
// `next_flip`: asked again after every step. `wait`: until then, or until something changes; false: the thread is to end.
template <class Pictures, class NextFlip, class Now, class Wait>
[[nodiscard]] VrrVblank WaitForVrrVblank(Pictures& pictures, const Vrr::Timing& timing, double last, const NextFlip& next_flip, const Now& now, const Wait& wait) {
	// Dynamic frame generation: a flip only queues its frame, and every vblank shows a real or a generated one, counting vblanks as time. So the vblanks
	// come one period apart, not for the flips (a flip is taken at the next one).
	const bool dynamic = pictures.FrameGenDynamic();
	for (;;) {
		const VrrFlip flip = next_flip();
		const double  due  = dynamic ? std::numeric_limits<double>::infinity() : flip.due;
		const double  next = Vrr::NextVblank(last, due, flip.pending && !dynamic, timing);
		const double  t    = now();
		if (timing.steady && t < next && t >= due) return {t, std::max(due, last), true, false, true};
		if (t >= next) return {t, next, due <= (timing.steady ? t : next), true, timing.steady};
		// Frame generation's paced 2x: the real frame behind a generated one, at its time, between flips; not a vblank for the title. (Infinite otherwise.)
		const double in = pictures.PendingFrameIn(timing.min_frame);
		if (in <= 0) {
			(void)pictures.PresentPendingFrame();
			continue;
		}
		if (!wait(std::min({next, t + in, timing.steady ? due : next}))) return {t, next, due <= next};
	}
}

} // namespace Libs::VideoOut
