// A change of the player's choices during play, by the menu or by the automatic start: whether it can be had, and what has to stop, to start or to be
// forgotten for it. The order of these steps is all there is here; the choices themselves are in Choices.
//
// The menu's thread, and for the automatic start one of its own. The refusal has a lock of its own; there is none here.
#pragma once

#include <atomic>
#include <optional>

#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

class Changes {
public:
	Changes(Title& title, Choices& choices, Guides& guides, Upscaler& upscaler, Frames& frames, const Emulator& emulator);
	Changes(const Changes&)            = delete;
	Changes& operator=(const Changes&) = delete;

	// ---- The menu ----
	void Apply(const Control::Settings& in);
	void SetFrameGen(Control::FrameGenMode mode);
	void SetRenderSize(const RenderResolution::Choice& row, bool now); // the Render resolution row, on a mapped table; `now` false: only logged
	void FindBestAgain(); // that row is a share of the mode's best size: it is looked for once more
	void SetSharpen(int step);
	void SetDespeckle(int mode);
	[[nodiscard]] bool Available(Control::UpscalerKind upscaler) const; // its files are on this PC (the others have checks of their own)

	// The upscaler that Apply did not take.
	[[nodiscard]] std::optional<Control::Shortfall> Refused() const { return refusal_.Get(); }
	void                                            ForgetRefusal(); // the player has been told

	// ---- The automatic start (Control::AutomaticStart) ----
	void InputProven();      // told by Title, on a thread of its own: this waits
	void FirstPacketTaken(); // told by Frames, on RECORD

private:
	void SetFrameGenWhenSlow(Control::FrameGenMode mode, const std::atomic<int>& frames);

	Title&           title_;
	Choices&         choices_;
	Guides&          guides_;
	Upscaler&        upscaler_;
	Frames&          frames_;
	const Emulator&  emulator_;
	Control::Refusal refusal_;
};

} // namespace Picture::Run
