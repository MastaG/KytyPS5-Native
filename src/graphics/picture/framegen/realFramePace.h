// Fixed 2x on a display that follows the flips (VRR), MAKO FG's: when the real frame is shown that a generated one went ahead of, so that the
// two reach the screen about half a frame's interval apart. All times in seconds.
#pragma once

namespace Picture::FrameGen {

class RealFramePace {
public:
	// A real frame came to be generated from (a flip). A gap over 250 ms, a pause or a load, starts the measuring over.
	void Flip(double now);
	// The generated picture before it was handed to the display, its work still on the GPU. Not `paced`, or without a known interval: the real
	// frame has no time of its own (Paced() is false) and waits for the next vblank or flip.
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
	// ... and it is there, on time: the lead moves by a tenth of what is left.
	void Shown(double now);
	// The waiting real frame is not shown any more. Its time must not become that of the next one, which may be another generator's and unpaced.
	void GivenUp() { wait_ = 0; }

	// The display's shortest frame: the real one stays at least that long (and 0.1 ms) behind, or the generated one would be cut short. True when
	// this changed the shortest wait.
	bool   SetShortestFrame(double seconds);
	double ShortestWait() const { return shortest_; }

	double Wait() const { return wait_; }
	double Interval() const { return interval_; }
	double Latency() const { return latency_; }
	double Lead() const { return lead_; }

private:
	[[nodiscard]] double Bounded(double wait) const;

	double flip_     = 0; // the last flip
	double interval_ = 0; // between flips, smoothed; 0: not known
	double latency_  = 0; // of a generated picture, from its flip to done, smoothed; 0: not known
	double done_     = 0; // when the waiting frame's generated one was done; 0: it is not
	double wait_     = 0; // from then; 0: not paced
	double due_      = 0; // the time the frame taken last was to be shown at
	double lead_     = 0; // 0 to 2 ms
	double shortest_ = 0.0084;
};

} // namespace Picture::FrameGen
