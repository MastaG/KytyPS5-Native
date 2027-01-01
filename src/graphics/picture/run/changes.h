// A change of the player's choices during play, by the menu or by the automatic start: whether it can be had, and what has to stop, to start or to be
// forgotten for it. The order of these steps is all there is here; the choices themselves are in Choices.
//
// The menu's thread, that of the menu's tick (Notices, which holds its own lock then), and for the automatic start one of its own. The lock is held for a whole
// change, so that one of them finds what the other has chosen; it is taken before every lock of the parts, and a change can take the time of reading /proc. RECORD and the game's threads never want it: their changes of the render size are
// one step on the atomic choices.
#pragma once

#include <atomic>
#include <mutex>
#include <optional>

#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/upscalerPick.h"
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
	void Apply(const Control::Change& asked);
	// Once more with the upscaler that the player has chosen, or that Kyty would pick: also after a run with QSSR that did not end in order. His press, never Kyty's, and
	// the only one that lifts that: Apply does not, for the menu goes back to QSSR with it too when he does not keep another.
	void TryAgain();
	void SetFrameGen(Control::FrameGenMode mode);
	void SetRenderSize(const RenderResolution::Choice& row, bool now); // the Render resolution row, on a mapped table; `now` false: only logged
	[[nodiscard]] bool CanChange(); // the title takes upscalers of Kyty's: by its profile, or on its PSSR path without one
	void FollowModeSizes(); // the loader has written other render sizes into the game's table of modes
	void FindBestAgain(); // that row is a share of the mode's best size: it is looked for once more
	void SetSharpen(int step);
	void SetDespeckle(int mode);
	void SetToneCurve(Control::ToneCurve curve);
	[[nodiscard]] bool Available(Control::UpscalerKind upscaler) const; // it can be chosen: its library is on this PC, or comes at the next start of a game

	// The upscaler that Apply did not take.
	[[nodiscard]] std::optional<Control::Shortfall> Refused() const { return refusal_.Get(); }
	void                                            ForgetRefusal(); // the player has been told

	// ---- Kyty's pick (Control::UpscalerPick), while Choices::Picks ----
	// The tick's: what has become of the upscaler of `seen`, and another one in its place where that is due. True: another runs or starts now.
	bool                                       Settle(const Control::UpscalerFacts& seen);
	[[nodiscard]] Control::UpscalerPick::Told Told() const; // what the player reads as asked for beside what runs

	// ---- The automatic start (Control::AutomaticStart) ----
	void InputProven();      // told by Title, on a thread of its own: this waits
	void FirstPacketTaken(); // told by Frames, on RECORD

private:
	void ApplyNow(const Control::Change& asked);
	void ApplyPicking(Control::Change asked);
	void PlayerChooses(Control::UpscalerKind upscaler);
	// Takes what the start has asked for as his choice, before Kyty puts anything in its place, which would pass for it later. False: that is not known yet, and nothing
	// can be picked.
	[[nodiscard]] bool TakeStartsChoice();
	[[nodiscard]] Control::UpscalerPick::Facts PickFacts(const Control::Settings& with) const;
	[[nodiscard]] Control::UpscalerKind        Pick(const Control::Settings& with);
	void TellPick();
	[[nodiscard]] long NeedOf(Control::UpscalerKind upscaler, const Control::Settings& with) const;
	void SetFrameGenNow(Control::FrameGenMode mode);
	bool StartFrameGen(Control::FrameGenMode mode, unsigned choices);
	void SetFrameGenWhenSlow(Control::FrameGenMode mode, unsigned choices, const std::atomic<int>& frames);

	Title&           title_;
	Choices&         choices_;
	Guides&          guides_;
	Upscaler&        upscaler_;
	Frames&          frames_;
	const Emulator&  emulator_;
	Control::Refusal refusal_;
	Control::UpscalerPick pick_;
	std::mutex       mutex_;
	mutable std::mutex          told_mutex_;
	Control::UpscalerPick::Told told_;
};

} // namespace Picture::Run
