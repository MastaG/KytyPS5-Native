// Frame generation at fixed 2x: every flip shows the picture generated between its frame and the one before, and the frame itself follows at
// its own time (RealFramePace), whichever generator made the picture. That is with VRR; at a fixed refresh rate each of the two waits for a refresh of
// its own (FrameGenSlots). KYTY_FRAMEGEN_PACE=0: the next flip, or the next vblank.
#pragma once
#include "graphics/picture/framegen/doubleCadence.h"
#include "graphics/picture/framegen/gameHold.h"
#include "graphics/picture/framegen/heldTry.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/presentation/fixedVblank.h"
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
	bool Tick(const VideoOut::FixedVblank& at);
	// The pictures of 2x wait for a refresh of their own there; not with VRR, and not without pacing.
	[[nodiscard]] bool InSlots() const { return !m_follows && m_common.host.pace.On(); }
	FrameGenSlots&     Slots() { return m_slots; }
	[[nodiscard]] double Interval() const { return m_pace.Interval(); } // between the game's frames, in seconds; 0: not known
	[[nodiscard]] bool Follows() const { return m_follows; } // the display follows the flips (VRR)
	[[nodiscard]] double Shortest() const { return m_shortest; } // the shortest time a picture stands on the display, in seconds; 0: not known
	// Seconds until the real frame is due, infinite if none waits or it has no time of its own. min_frame: the display's shortest frame (0: not
	// known).
	double PendingIn(double min_frame);

	[[nodiscard]] bool HoldsReal() const { return m_cadence.HoldsReal() || !m_slots.Empty(); }
	// A flip that no picture can be made for: other layers than the game's picture alone.
	void NotOurs() { NoPicture(); }
	// The game's frames have another look (their encoding, HDR or not, or their size): no picture is made between two of different ones.
	void Another();
	// Frame generation at 2x is not what runs, from here on.
	void Rest();
	// The waiting real frame is not shown any more. It goes back to the pool, unless it is `kept`, which the caller has.
	void GiveUp(const Frame* kept);

private:
	Frame* Generate(Frame& real); // FrameGen::Driver::Between::picture
	// At a fixed refresh rate and not paced a flip waits while its predecessor's real frame is shown: the game keeps to half the rate, also when a
	// picture could not be made.
	[[nodiscard]] bool GameWaits() const { return !m_follows && !m_common.host.pace.On(); }
	void ShowGenerated(Frame& generated);
	// Pictures that come later (FrameGen::Driver::PicturesCome): the real frame does not wait for one that is late.
	void DropComing(bool late);
	void NotSeen(Frame& generated); // it goes back; how long it takes is looked at all the same
	bool LeftBehind(Frame& real);   // the program is too slow for this game: false, as Unpaired
	void Learn(double flip, double took); // of a picture that nobody saw
	bool               Unpaired(); // no picture before this frame; false
	void               NoPicture();
	[[nodiscard]] bool Holds() const { return m_common.host.pace.On() && m_common.host.pace.hold && m_shortest > 0; }
	[[nodiscard]] double WouldStand() const { return Holds() && Picture::FrameGen::GameHold::Fits(m_shortest) ? 2 * m_shortest : 0; } // each of the game's frames, held for pictures
	void               TellHold(); // for how long the game's frames stand now, when that has changed
	[[nodiscard]] bool Room();
	void               ResetGenerators();
	void ShowReal();
	void CountPace(bool on_time, double late);

	FrameGenCommon&                  m_common;
	FrameGenSlots                    m_slots {m_common};
	Picture::FrameGen::DoubleCadence m_cadence;
	Picture::FrameGen::RealFramePace m_pace;
	Picture::FrameGen::GameHold      m_hold;
	double                           m_held = 0; // as told
	Picture::FrameGen::RoomForTwo    m_room; // without the hold
	FrameGenHost::Room               m_told = FrameGenHost::Room::There;
	double                           m_menu_until = 0; // so long the game's speed is not that of play: Kyty's menu is open, or was a moment ago
	bool                             m_makes = true; // pictures, since the last flip
	double                           m_none_for = 0; // ... the display's shortest frame that there is none for
	double                           m_shortest       = 0;
	FkatMark                        m_given;                    // the last of the game's frames that the generator got (KYTY_FKAT)
	Frame*                           m_real           = nullptr; // while m_cadence.HoldsReal()
	FrameGenCommon::Made             m_generated;                // the picture it waits behind
	Frame*                           m_coming = nullptr;         // ... while that is still being made (FrameGenCommon::StillComing)
	FrameGenCommon::Made             m_unseen;                   // one of those that nobody waits for any more, while the program is at it
	double                           m_unseen_from = 0;          // ... its flip
	double                           m_try_at = 0;               // while it is too slow: when the next picture is made to see whether it still is
	int                              m_tries  = 0;               // ... and how many frames it may take for that
	Picture::FrameGen::HeldTry       m_held_try;                 // the same with the game held
	uint64_t                         m_flips     = 0;
	int                              m_not_taken = 0;            // so many tries in a row the generator did not take the frame
	double                           m_generated_at   = 0;       // when that was handed over; from when it is seen done, that time
	bool                             m_follows = false; // the display follows the flips: PendingIn is asked, not Tick
	bool                             m_tell_shortest = false; // the shortest wait has changed
};

} // namespace Libs::Graphics
