// What starts by itself: an upscaler once the game's input for it is proven (KYTY_UPSCALER=auto), frame generation with it, or once the game
// misses its frame rate (KYTY_FRAMEGEN=auto). A choice the player makes in the menu before that takes its place.
#pragma once
#include "graphics/picture/control/settings.h"

#include <atomic>
#include <optional>

namespace Picture::Control {

class AutomaticStart { // any thread
public:
	void Wait(const Start& start, bool framegen_when_slow); // (what the player has chosen before does not wait)

	void UpscalerChosen() { upscaler_waits_.store(false); }
	void FrameGenChosen();
	// How often one was chosen: who takes frame generation's start and acts later, sees by it whether the player has chosen meanwhile.
	[[nodiscard]] unsigned FrameGenChoices() const { return chosen_.load(); }

	// Each is given once.
	std::optional<UpscalerKind> TakeUpscaler();
	FrameGenMode                TakeFrameGen(); // Off: none waits
	[[nodiscard]] bool          FrameGenWhenSlow() const { return when_slow_.load(); }

	// Waits on the calling thread for as long as it takes: the frame rate once it is low, nothing when the player has chosen meanwhile. `frames`:
	// goes up by one with each frame of the game. One that keeps up by itself is left alone: for its pictures the display has no refresh (and with
	// KYTY_FRAMEGEN_PACE=0 it would be held to half the refresh rate).
	struct Time {
		double (*now)()          = nullptr; // in seconds
		void (*sleep)(int seconds) = nullptr;
	};
	std::optional<double> WaitUntilSlow(const std::atomic<int>& frames, const Time& time) const;

private:
	std::atomic<bool>         upscaler_waits_ {false}, when_slow_ {false};
	std::atomic<UpscalerKind> upscaler_ {UpscalerKind::Hlx};
	std::atomic<FrameGenMode> framegen_ {FrameGenMode::Off};
	std::atomic<unsigned>     chosen_ {0};
};

} // namespace Picture::Control
