// Which generator makes the pictures between the game's, and at which cadence.
#pragma once
#include "graphics/picture/framegen/generators.h"

#include <cstdint>

namespace Picture::FrameGen {

// What the player has chosen. Two that differ are two starts: another generator, with another need of memory.
struct Choice {
	Maker    maker   = Maker::None;
	bool     dynamic = false; // pictures only for the vblanks the game misses (DynamicCadence); else one between every two (DoubleCadence)
	uint32_t variant = 0;     // MAKO FG, HelixSR: counts the player's changes of the row that says which variant or size
	friend bool operator==(const Choice&, const Choice&) = default;
};

class Errands;

// Leave to run `choice`. Another number is another start: what was made under the last one goes first (both at once would not fit).
struct Grant {
	Choice   choice; // maker None: nothing may run
	uint32_t number  = 0;
	Errands* errands = nullptr; // where the generator leaves what PRESENT must not wait for: the stage's (errands.h). Null without a number
	friend bool operator==(const Grant&, const Grant&) = default;
};

} // namespace Picture::FrameGen
