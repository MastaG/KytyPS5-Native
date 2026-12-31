// What the player is told about frame generation, from the state of its stage alone (framegen/stageState.h).
#pragma once
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Picture::Control {

struct FrameGenRows { // fallbacks; nothing: the row runs as asked
	std::optional<Shortfall> failed; // row "framegen"
	std::optional<Shortfall> waits;  // row "framegen_pause"
};
// `asked`: the player's choice, by name. `trouble`: Stage::Told.
FrameGenRows FrameGenShortfalls(const Picture::FrameGen::Machine& now, const std::string& asked, Picture::FrameGen::Trouble trouble);
Because      BecauseOf(Picture::FrameGen::Trouble trouble);
// Why the generated frames of a title with a way to a picture without HUD (adapters/hud/ways.h) come without one.
enum class HudMiss : uint8_t {
	None,     // they do not, or nobody can say yet
	NoMemory, // for the copy that stands in where the HUD goes into the picture before Kyty can copy it (adapters/hud/hdrHud.h)
	NotKnown, // the profile's passes are not the ones that this version of the game draws with
};
// Row "framegen_hud": frame generation runs, and the HUD moves with the scene. Told once a start of the game, as every fallback.
std::optional<Shortfall> HudWithTheScene(HudMiss miss);
// Whether a pause of frame generation is worth a message when it begins: want of memory or of room on the display, or a fault. Not one that every start has,
// nor one while the game shows no scene, a menu or its map.
bool PauseIsNews(const Fallback& f);
// What it waits for; None: it does not, or not for anything the player could mind.
Because FrameGenWaitsFor(const Picture::FrameGen::Machine& now);

} // namespace Picture::Control
