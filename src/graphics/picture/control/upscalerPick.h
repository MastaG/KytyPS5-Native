// Which upscaler makes the picture where the game brings none of its own: on its PSSR path. The player's choice, else QSSR, else FSR 3.1.6 (Kyty); what
// cannot run, or has failed, is left out. The player's choice is not changed by that, and comes back when what was in its way has passed.
//
// Pure, and of one thread at a time (Run::Changes). It is asked twice a second.
#pragma once
#include <array>
#include <cstddef>

#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/memory/returnRule.h"
#include "graphics/picture/memory/systemMemory.h"

namespace Picture::Control {

class UpscalerPick {
public:
	static constexpr size_t kCount = static_cast<size_t>(UpscalerKind::Count);
	struct Facts {
		std::array<Cause, kCount> against {}; // why one cannot start here at all, as far as that is known before it is tried
		std::array<long, kCount>  need {};    // MiB for a start of it now; < 0: not known
	};
	struct Told { // what the player reads as asked for, when another one runs. Game: nothing to tell
		UpscalerKind asked = UpscalerKind::Game;
		Cause        why {};
		bool         operator==(const Told&) const = default;
	};

	void Choose(UpscalerKind by_player); // Game: he has chosen none. What has failed before may try again
	void OtherSize();                    // likewise for what lacked memory
	[[nodiscard]] UpscalerKind Chosen() const { return chosen_; }

	// ---- What came of a pick ----
	void Runs(UpscalerKind which);                                        // a tick of its run
	void Failed(UpscalerKind which, const Cause& why, bool passes, long need); // `passes`: it may try again by itself later. As often as it is seen

	// What is to run now. `runs`: what does. `now` and `given_back`: as Memory::Judge's, for one that waits for memory.
	UpscalerKind Next(const Facts& facts, UpscalerKind runs, const Memory::SystemMemory& now, long given_back);
	[[nodiscard]] bool WaitsForMemory() const; // Next reads `now`
	[[nodiscard]] Told ToTell(const Facts& facts, UpscalerKind runs) const;

private:
	// The time of the upscaler that waits alone (Memory::ReturnRule::kUpscaler), counted in the ticks of Next: half a second each.
	static constexpr Memory::ReturnRule::Pace kPace {.margin_mib = 64, .calm = 10, .most_calm = 1280, .long_run = 600};
	struct Held {
		Cause              why {}; // of its last failure; None: there is nothing against it
		bool               passes = false;
		Memory::ReturnRule back {kPace};
	};
	[[nodiscard]] std::array<UpscalerKind, 3> Order() const { return {chosen_, UpscalerKind::Qssr, UpscalerKind::Fsr3}; }
	Held&                                     Of(UpscalerKind which) { return held_[static_cast<size_t>(which)]; }
	[[nodiscard]] const Held&                 Of(UpscalerKind which) const { return held_[static_cast<size_t>(which)]; }

	UpscalerKind             chosen_ = UpscalerKind::Game;
	std::array<Held, kCount> held_ {};
};

} // namespace Picture::Control
