// Which generator makes the pictures between the game's, at which cadence, and what becomes of the one there is.
#pragma once
#include <cstdint>

namespace Picture::FrameGen {

enum class Maker : uint8_t { None, Fsr3, Mako };

struct Choice {
	Maker maker   = Maker::None;
	bool  dynamic = false; // pictures only for the vblanks the game misses (DynamicCadence); else one between every two (DoubleCadence)
	friend bool operator==(const Choice&, const Choice&) = default;
};

// `runs`: switched on, and not paused for lack of memory. Without it there is no generator at all: they hold hundreds of MiB.
constexpr Choice Choose(bool runs, Maker set, bool dynamic) {
	if (!runs) return {};
	return {set, dynamic};
}

// What happens to MAKO FG's generator before it gets a frame. `made_for` and `variant` count the player's changes of the variant row: another
// variant is another generator, and the old one goes first (both at once would not fit).
enum class Change : uint8_t { Keep, Make, Renew };
constexpr Change ChangeFor(bool there_is_one, uint32_t made_for, uint32_t variant) {
	if (!there_is_one) return Change::Make;
	return made_for == variant ? Change::Keep : Change::Renew;
}

} // namespace Picture::FrameGen
