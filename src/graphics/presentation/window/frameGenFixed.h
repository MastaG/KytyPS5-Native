// Frame generation at fixed 2x: every flip shows the picture generated between its frame and the one before, and the frame itself follows at
// the next vblank or, on a display that follows the flips (VRR), at its own time (RealFramePace), whichever generator made the picture.
#pragma once
#include "graphics/picture/framegen/doubleCadence.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/presentation/window/frameGenCommon.h"

#include <cstdint>

namespace Libs::Graphics {

class FixedFrameGen final {
public:
	using Frame = Presenter::Frame;
	explicit FixedFrameGen(FrameGenCommon& common): m_common(common) {}

	// A flip's real frame, with none waiting (ShowPending). True: the generated picture is on screen, and `real` is kept for its time. False:
	// the caller shows `real`. The grant's generator is made for it.
	bool Flip(Frame& real, const FrameGen::Grant& grant);
	// Shows what is due after the last flip, before the next one. False: nothing.
	bool ShowPending();
	// The same at a vblank of a fixed refresh rate, or at the time that PendingIn gave.
	bool ShowAtVblank();
	// Seconds until the real frame is due, infinite if none waits or it has no time of its own. min_frame: the display's shortest frame (0: not
	// known).
	double PendingIn(double min_frame);

	[[nodiscard]] bool HoldsReal() const { return m_cadence.HoldsReal(); }
	// The waiting real frame is not shown any more. It goes back to the pool, unless it is `kept`, which the caller has.
	void GiveUp(const Frame* kept);

private:
	// The picture between `real` and the frame before it, submitted (its present_tick); null: none.
	Frame* GenerateFsr3(Frame& real);
	Frame* GenerateMako(Frame& real);
	void ShowGenerated(Frame& generated, Frame& real);
	void ShowReal();
	void CountPace(bool on_time, double late);

	FrameGenCommon&                  m_common;
	Picture::FrameGen::DoubleCadence m_cadence;
	Picture::FrameGen::RealFramePace m_pace;
	Frame*                           m_real           = nullptr; // while m_cadence.HoldsReal()
	uint64_t                         m_generated_tick = 0;       // the submission of the picture it waits behind
	double                           m_generated_at   = 0;       // when that was handed over; from when it is seen done, that time
	uint64_t                         m_flips          = 0;       // for FSR 3, for the log
	// The display follows the flips: PendingIn is asked, which nobody does at a fixed refresh rate. Asked: since the last ShowAtVblank.
	bool                             m_follows = false, m_asked = false;
	bool                             m_tell_shortest = false; // the shortest wait has changed
};

} // namespace Libs::Graphics
