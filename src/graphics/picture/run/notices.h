// What the player is told: the menu's line, and the rows that do not run as asked (control/upscalerStatus.h has the sentences). It reads the other objects
// and changes nothing but who sharpens and whether the game's engine upsamples, which follow from what runs.
//
// The menu's tick, which one thread at a time does; the line is asked for on the same. No lock.
#pragma once

#include <string>

#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/changes.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/hudPicture.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

class Notices {
public:
	Notices(const Title& title, Choices& choices, Guides& guides, const HudPicture& hud, Upscaler& upscaler, Frames& frames, const Changes& changes,
	        const Emulator& emulator);
	Notices(const Notices&)            = delete;
	Notices& operator=(const Notices&) = delete;

	std::string Line(); // for the menu's header: what no row says; up to three sentences, or ""
	// The rows that do not run as asked, into Control's store: the only place that reports or clears them, frame generation's own two apart (Guides). From
	// the menu's tick (presents and direct flips); does something every half second at most.
	void Tick();

private:
	Control::UpscalerFacts      Facts();
	[[nodiscard]] const char*   NoProfile() const;
	Control::WayIn              WayInto();
	bool                        ToldWithoutWay(); // Kyty has no way into this title: the player is told
	void                        TellGuides();
	void                        TellBackend();
	void                        LogBackend();
	void                        SharpenWith(bool title_stands_in);

	const Title&      title_;
	Choices&          choices_;
	Guides&           guides_;
	const HudPicture& hud_;
	Upscaler&         upscaler_;
	Frames&           frames_;
	const Changes&    changes_;
	const Emulator&   emulator_;

	double      last_ = -1;           // when Tick did something
	bool        title_sharpens_ = false;
	std::string backend_told_;        // why the last one fell back
};

} // namespace Picture::Run
