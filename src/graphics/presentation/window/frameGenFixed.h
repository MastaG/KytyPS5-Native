// Frame generation at fixed 2x: every flip shows the picture generated between its frame and the one before, and the frame itself follows at
// the next vblank, or with MAKO FG on a VRR display at its own time (RealFramePace).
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
	// Shows what is due after the last flip. False: nothing.
	bool ShowPending();
	// Seconds until the real frame is due, infinite if none waits or it has no time of its own. min_frame: the display's shortest frame (0: not
	// known).
	double PendingIn(double min_frame);

	[[nodiscard]] bool HoldsReal() const { return m_cadence.HoldsReal(); }
	// The waiting real frame is not shown any more. It goes back to the pool, unless it is `kept`, which the caller has.
	void GiveUp(const Frame* kept);

private:
	bool FlipFsr3(Frame& real, const FrameGen::Grant& grant);
	bool FlipMako(Frame& real, const FrameGen::Grant& grant);
	void ShowGenerated(Frame& generated, Frame& real);
	void ShowReal();
	void TellPace(bool on_time);

	FrameGenCommon&                  m_common;
	Picture::FrameGen::DoubleCadence m_cadence;
	Picture::FrameGen::RealFramePace m_pace;
	Frame*                           m_real           = nullptr; // while m_cadence.HoldsReal()
	uint64_t                         m_generated_tick = 0;       // MAKO FG: the submission of the picture it waits behind
	uint64_t                         m_flips          = 0;       // for FSR 3, for the log
	bool                             m_timed          = false;   // somebody asked for the waiting frame's time (only a display with VRR does)
	uint64_t                         m_on_time = 0, m_early = 0; // paced real frames that were asked for, for the log
};

} // namespace Libs::Graphics
