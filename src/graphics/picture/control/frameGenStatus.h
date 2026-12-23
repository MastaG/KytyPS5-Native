// What the player is told about frame generation, from the state of its stage alone (framegen/stageState.h).
#pragma once
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stageState.h"

#include <optional>
#include <string>

namespace Picture::Control {

struct FrameGenRows { // fallbacks; nothing: the row runs as asked
	std::optional<Shortfall> failed; // row "framegen"
	std::optional<Shortfall> waits;  // row "framegen_pause"
};
// `asked`: the player's choice, by name. `trouble`: why it has failed.
FrameGenRows FrameGenShortfalls(const Picture::FrameGen::Machine& now, const std::string& asked, const std::string& trouble);
// Row "framegen_hud": frame generation runs, but in HDR the game's HUD goes into the picture before Kyty can copy it (adapters/hud/hdrHud.h), and
// there was no memory for the copy that stands in. Told once a start of the game, as every fallback.
std::optional<Shortfall> HudWithTheScene(bool no_memory_for_the_copy);
// What it waits for; "": it does not, or not for anything the player could mind.
const char* FrameGenWaitsFor(const Picture::FrameGen::Machine& now);

} // namespace Picture::Control
