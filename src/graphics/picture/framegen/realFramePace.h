// Fixed 2x on a display that follows the flips (VRR), whichever generator: when the real frame is shown that a generated one went ahead of, so that the
// two reach the screen about half a frame's interval apart. All times in seconds.
#pragma once
#include "graphics/picture/framegen/lateFrame.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace Picture::FrameGen {

enum class PaceMode : uint8_t {
	// The real frame waits for the next vblank or flip. With VRR that is the next flip, just before the next generated picture: the real frame stays
	// one refresh, the generated one the rest.
	Off,
	Halfway, // half an interval after the generated picture is done
	Midway,  // the middle between it and the next generated one's predicted time
};
struct PaceSettings {
	PaceMode mode = PaceMode::Midway;
	// The real frame is asked for early by how late it was shown so far, so that it goes to the display at its time. Without it the present thread
	// wakes at the time and then presents: in PPSA38500 that returned 0.6-0.8 ms after the time (p50, 2026-12-18, MAKO FG), and the real frame
	// reached the display about 1 ms past midway.
	bool lead = true;
	// The real frame's swapchain image is drawn right after the generated picture was presented, queued behind that one's own work, and at its time
	// only handed over. Drawn at its time, it runs behind whatever the title has queued since: in PPSA38500 the real frame reached the display 4.3 ms
	// after Kyty presented it, against 2.4 ms from done for the generated one (p50, n=1, MAKO FG), and was then held the 8.33 ms minimum in 69 % of
	// intervals. With it, refreshes at that minimum went from 36.9 to 28.4 %, at 47.39 against 47.62 fps (n=3+3).
	bool draw_ahead = true;
	// The game is held at half of what the display takes (gameHold.h). Without it 2x makes no picture while the display has no refresh for a second one.
	bool hold = true;

	[[nodiscard]] bool On() const { return mode != PaceMode::Off; }
	friend bool        operator==(const PaceSettings&, const PaceSettings&) = default;
};

class RealFramePace {
public:
	// A real frame came to be generated from (a flip). A late one (lateFrame.h) leaves the interval as it is; one more than 250 ms after the last is late
	// in any case. `grain`: the title's vblank at a fixed refresh rate, which its flips come at; 0 with VRR.
	void Flip(double now, double grain);
	[[nodiscard]] bool LateFlip() const { return late_; } // the last one was: Alone
	// The generated picture before it was handed to the display, its work still on the GPU. Not `paced`: the real frame has no time of its own (Paced() is
	// false) and waits for the next vblank or flip. Without a known interval, after a start or a pause, it follows as soon as the display can show it:
	// the game may not flip again for long.
	void Generated(bool paced);
	// The generated picture is done on the GPU: the real one follows half an interval later or, for `midway`, halfway to the next generated one,
	// predicted at the next flip plus the usual time from flip to done.
	void Done(double now, bool midway);

	[[nodiscard]] bool   Paced() const { return wait_ != 0; }
	[[nodiscard]] bool   IsDone() const { return done_ != 0; }
	// How long until the real frame is asked for. With `lead`, earlier by what its showing took so far.
	[[nodiscard]] double In(double now, bool lead) const { return done_ + wait_ - (lead ? lead_ : 0.0) - now; }

	// The real frame goes to the display now. False: before its time, because the next flip came first.
	bool Taken(double now, bool lead);
	// ... and it is there, on time: the lead moves by a tenth of what is left. A swapchain that was made anew or a stall says nothing about it.
	void Shown(double now);
	// ... so long after its time.
	[[nodiscard]] double Late(double now) const { return now - due_; }
	// With VRR a picture stands for the display's shortest frame at least. Where the game's interval has no room for two of those, pictures wait for the
	// display, and more with every pair. Handed: one went to it, at `now` or when it is done, if later.
	void Handed(double now) { free_ = std::max(now, free_) + shortest_ - kBeside; }
	// The display is behind by nearly a picture: the generated one that comes now is left out,
	[[nodiscard]] bool Crowded(double now) const { return free_ - now - latency_ > 0.75 * shortest_; }
	// and its real frame goes out as soon as the display has a place for it.
	void Alone(double now) {
		done_ = now;
		wait_ = std::max(free_ - now, 1e-6);
	}

	// ---- A generated picture that comes later, from a program of its own (frameGenDriver.h, PicturesCome) ----
	// How long the real frame can still leave it: until its own time, the usual one for a picture and the wait behind it, or the last moment that a picture is worth showing at.
	[[nodiscard]] double Leaves(double now) const { return flip_ + (latency_ > 0 ? std::min(latency_ + wait_, Latest()) : Latest()) - now; }
	// A picture that nobody saw was made in so long, or was not made in it.
	static constexpr double kLongest = 0.1; // and no more is learned from one that takes longer
	void Took(double seconds) {
		if (interval_ == 0) return;
		const double took = std::clamp(seconds, 0.001, kLongest);
		Note(took);
		// A few late pictures among others in time are a hiccup: the middle one of the last nine counts. (PPSA38500: three in a row, 0.1 s, at 29 a second before and after.)
		double middle = took;
		if (known_ >= 3) {
			auto       last = took_;
			const auto from = last.end() - static_cast<std::ptrdiff_t>(known_), at = from + static_cast<std::ptrdiff_t>((known_ - 1) / 2);
			std::nth_element(from, at, last.end());
			middle = *at;
		}
		latency_ = latency_ == 0 ? middle : 0.5 * (latency_ + middle);
	}
	// ... and it is known by now, whatever was before.
	void Learned(double seconds) {
		latency_ = std::clamp(seconds, 0.001, kLongest);
		took_.fill(latency_);
		known_ = took_.size();
	}
	// One that takes so long is there in time, and not by a hair. `held`: as below.
	[[nodiscard]] bool Fits(double seconds, double held) const { return seconds <= 0.9 * LatestOf(std::max(interval_, held)); }
	// They take longer than the game leaves them. (Over when they are a tenth below that.) `held`: how long each of its frames would stand if there were pictures (gameHold.h; 0: as
	// long as now). Without them it is let go and faster, and a program that is fast enough for the held game would never be seen to be.
	[[nodiscard]] bool TooSlow(double held) {
		return too_slow_ = interval_ > 0 && latency_ > (too_slow_ ? 0.9 : 1.0) * LatestOf(std::max(interval_, held));
	}

	// The frames have another look from here on (HDR, a size): what was learned of the time they take is not theirs.
	void Another() {
		latency_ = lead_ = 0;
		known_           = 0;
		first_           = true;
	}

	// The display's shortest frame: the real one stays at least that long (and 0.1 ms) behind, or the generated one would be cut short. True when
	// this changed the shortest wait.
	bool   SetShortestFrame(double seconds);
	double ShortestWait() const { return shortest_; }

	double Wait() const { return wait_; }
	double Interval() const { return interval_; }
	double LastFlip() const { return flip_; }
	double Latency() const { return latency_; }
	double Lead() const { return lead_; }

private:
	void Note(double took) { // a picture, seen or not
		std::rotate(took_.begin(), took_.begin() + 1, took_.end());
		took_.back() = took;
		known_       = std::min(known_ + 1, took_.size());
	}
	[[nodiscard]] double Bounded(double wait) const;
	// After a flip. The real frame has to be out when the next flip comes, and the display shows the picture before it for a while: half its shortest frame at least.
	[[nodiscard]] double LatestOf(double interval) const { return std::max(interval - 0.5 * shortest_, 0.5 * interval); }
	[[nodiscard]] double Latest() const { return interval_ > 0 ? LatestOf(interval_) : 0.025; }

	double flip_     = 0; // the last flip
	LateFrame late_frame_;
	bool      late_ = false;
	double interval_ = 0; // between flips, smoothed; 0: not known
	double latency_  = 0; // of a generated picture, from its flip to done, smoothed; 0: not known
	std::array<double, 9> took_ {}; // the last pictures, the newest last
	size_t                known_ = 0; // so many of them
	double done_     = 0; // when the waiting frame's generated one was done; 0: it is not
	double wait_     = 0; // from then; 0: not paced
	double due_      = 0; // the time the frame taken last was to be shown at
	double lead_     = 0; // 0 to 2 ms
	static constexpr double kBeside = 0.0001; // of the shortest wait beside the display's shortest frame
	bool   first_    = false; // the next one shown tells the lead at once
	double free_     = 0; // when the display can show another picture
	double shortest_ = 0.0084;
	bool   too_slow_ = false;
};

} // namespace Picture::FrameGen
