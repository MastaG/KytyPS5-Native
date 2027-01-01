// What the player is told: the menu's line, and the rows that do not run as asked (control/upscalerStatus.h has the sentences). It reads the other objects,
// has Changes put another upscaler in the place of one that has failed, and changes nothing else but who sharpens and whether the game's engine upsamples, which
// follow from what runs.
//
// Any thread may ask for the line, and tick: the menu does, from presents, direct flips or a thread of its own. The lock is for the tick alone, which one thread
// does at a time and the others leave to it.
#pragma once

#include <mutex>
#include <string>

#include "graphics/picture/adapters/taa/jitterRound.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/changes.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/hudPicture.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/toneRoute.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

class Notices {
public:
	Notices(const Title& title, Choices& choices, Guides& guides, HudPicture& hud, Upscaler& upscaler, Frames& frames, Changes& changes, ToneRoute& tone,
	        const Emulator& emulator);
	Notices(const Notices&)            = delete;
	Notices& operator=(const Notices&) = delete;

	std::string Line(); // for the menu's header: what no row says; up to three sentences, or ""
	// The rows that do not run as asked, into Control's store: the only place that reports or clears them, frame generation's own two apart (Guides). From
	// the menu's tick (presents and direct flips); does something every half second at most.
	void Tick();

private:
	Control::UpscalerFacts      Facts();
	[[nodiscard]] Control::Because NoProfile() const;
	Control::WayIn              WayInto();
	bool                        ToldWithoutWay(); // Kyty has no way into this title: the player is told
	void                        TellGuides();
	void                        TellBackend();
	void                        LogBackend();
	void                        SharpenWith(bool title_stands_in);
	void                        LogIdle(bool idle);
	void                        LogOwnWay(bool own);
	void                        FollowJitterRound(bool title_stands_in);
	void                        FollowPicture(bool by_title); // by the title's own TAA, or by an upscaler of Kyty's

	const Title&      title_;
	Choices&          choices_;
	Guides&           guides_;
	HudPicture&       hud_;
	Upscaler&         upscaler_;
	Frames&           frames_;
	Changes&          changes_;
	ToneRoute&        tone_;
	const Emulator&   emulator_;

	std::mutex  ticks_;               // for what follows
	double      last_ = -1;           // when Tick did something
	bool        title_sharpens_ = false;
	std::string backend_told_;        // why the last one fell back
	bool        idle_told_ = false, own_way_told_ = false;
	Adapters::Taa::JitterRound jitter_round_;
};

} // namespace Picture::Run
