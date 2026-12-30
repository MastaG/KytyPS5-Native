// Pictures that wait for their refresh, at a fixed rate (Picture::FrameGen::SlotPace says for which): at most one goes to the display in a refresh.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/slotPace.h"
#include "graphics/presentation/fixedVblank.h"
#include "graphics/presentation/window/frameGenCommon.h"

#include <cstdint>
#include <deque>

namespace Libs::Graphics {

class FrameGenSlots final {
public:
	using Frame = Presenter::Frame;
	explicit FrameGenSlots(FrameGenCommon& common): m_common(common) {}

	// Every vblank, before its flip: SlotPace::Tick.
	void Tick(const VideoOut::FixedVblank& at);
	// A real frame and the generated picture before it, whose submission is its present_tick, at the vblank of their flip.
	void Pair(Frame& generated, Frame& real);
	// A real frame alone, for the next free refresh. `interval`: between the game's frames, in seconds; 0: not known.
	void Alone(Frame& real, double interval);
	// The one that is due; `any`: the next one, due or not (VRR has come on, and nobody counts refreshes any more). False: none.
	bool ShowDue(bool any = false);
	// Seconds until one is due, 0 or less: now; infinite: none waits.
	double In();

	[[nodiscard]] double Refresh() const { return m_pace.Period(); } // of the display, in seconds; 0: not known
	[[nodiscard]] double Vblank() const { return m_pace.Period() * m_pace.Slots(); } // of the title
	[[nodiscard]] bool   Empty() const { return m_waiting.empty(); }
	// Nothing waits any more. The frames go back to the pool, but for `kept`, which the caller has.
	void Clear(const Frame* kept);
	// For the dynamic cadence, which shows its pictures itself: a generated one was done so long after its vblank, and how much later than theirs its
	// pictures go out for it, in seconds.
	void                 Done(double latency) { m_pace.Done(latency); }
	[[nodiscard]] double Late() const { return m_pace.Late() * m_pace.Period(); }
	[[nodiscard]] int64_t Now() const { return m_pace.Slot(Picture::MonoSec()); } // the refresh that is on, for the counts
	// The real frame of this flip is shown by itself.
	void Passed() { m_pace.Passed(Picture::MonoSec()); }
	// The next pair follows no other.
	void Break() { m_pace.Break(); }

private:
	struct Waiting {
		Frame*  frame     = nullptr;
		bool    generated = false;
		int64_t slot      = 0;
		bool    to_draw   = false; // ahead of its time, once it has come
	};
	// No more wait than this: each keeps 32 MiB at 4K.
	static constexpr size_t kMost = 4;

	void Add(const Waiting& w);

	FrameGenCommon&             m_common;
	Picture::FrameGen::SlotPace m_pace;
	std::deque<Waiting>         m_waiting; // the next one first
	int64_t                     m_shown = -1;   // the last one that a picture was handed over in
	FrameGenCommon::Made        m_made;         // the last generated picture
	double                      m_flip  = 0;    // its flip
	bool                        m_seen  = true; // it is done
};

} // namespace Libs::Graphics
