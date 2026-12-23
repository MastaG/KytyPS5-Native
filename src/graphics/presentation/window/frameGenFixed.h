// Frame generation at fixed 2x: every flip shows the picture generated between its frame and the one before, and the frame itself follows at
// its own time (RealFramePace), whichever generator made the picture. That is with VRR; at a fixed refresh rate each of the two waits for a refresh of
// its own (FrameGenSlots). KYTY_FRAMEGEN_PACE=0: the next flip, or the next vblank.
#pragma once
#include "graphics/picture/framegen/doubleCadence.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/presentation/window/frameGenCommon.h"
#include "graphics/presentation/window/frameGenSlots.h"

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
	// At a fixed refresh rate: every vblank, before its flip. True: the flip has to wait for the next one, a real frame was shown (not paced).
	bool Tick(int slots, double lead);
	// The pictures of 2x wait for a refresh of their own there; not with VRR, and not without pacing.
	[[nodiscard]] bool InSlots() const { return !m_follows && m_common.host.pace.On(); }
	FrameGenSlots&     Slots() { return m_slots; }
	[[nodiscard]] double Interval() const { return m_pace.Interval(); } // between the game's frames, in seconds; 0: not known
	[[nodiscard]] bool Follows() const { return m_follows; } // the display follows the flips (VRR)
	// Seconds until the real frame is due, infinite if none waits or it has no time of its own. min_frame: the display's shortest frame (0: not
	// known).
	double PendingIn(double min_frame);

	[[nodiscard]] bool HoldsReal() const { return m_cadence.HoldsReal() || !m_slots.Empty(); }
	// The game's frames have another look (their encoding, HDR or not, or their size): no picture is made between two of different ones.
	void Another();
	// Frame generation at 2x is not what runs, from here on.
	void Rest();
	// The waiting real frame is not shown any more. It goes back to the pool, unless it is `kept`, which the caller has.
	void GiveUp(const Frame* kept);

private:
	// The picture between `real` and the frame before it, submitted (its present_tick); null: none.
	Frame* GenerateFsr3(Frame& real);
	Frame* GenerateMako(Frame& real);
	// At a fixed refresh rate and not paced a flip waits while its predecessor's real frame is shown: the game keeps to half the rate, also when a
	// picture could not be made.
	[[nodiscard]] bool GameWaits() const { return !m_follows && !m_common.host.pace.On(); }
	void ShowGenerated(Frame& generated, Frame& real);
	bool               Unpaired(); // no picture before this frame; false
	[[nodiscard]] bool Room();
	void               ResetGenerators();
	void ShowReal();
	void CountPace(bool on_time, double late);

	FrameGenCommon&                  m_common;
	FrameGenSlots                    m_slots {m_common};
	Picture::FrameGen::DoubleCadence m_cadence;
	Picture::FrameGen::RealFramePace m_pace;
	Picture::FrameGen::RoomForTwo    m_room;
	double                           m_shortest       = 0;       // the shortest frame of a display with VRR; 0: not known
	Frame*                           m_real           = nullptr; // while m_cadence.HoldsReal()
	uint64_t                         m_generated_tick = 0;       // the submission of the picture it waits behind
	double                           m_generated_at   = 0;       // when that was handed over; from when it is seen done, that time
	uint64_t                         m_flips          = 0;       // for FSR 3, for the log
	bool                             m_follows = false; // the display follows the flips: PendingIn is asked, not Tick
	bool                             m_tell_shortest = false; // the shortest wait has changed
};

} // namespace Libs::Graphics
