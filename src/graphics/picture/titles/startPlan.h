// The plan a game was started with to render at a fixed size (KYTY_RENDER_PRESET_PATCH): the run script chooses it for the player's preset, the
// loader has put its numbers into the executable before the game ran.
#pragma once
#include <string>

#include "graphics/picture/titles/renderSize.h"

namespace Picture::Titles {

struct StartPlan {
	bool applied = false;
	int  lines   = kFullLines; // the height of the output its size was chosen for
};
// `file`: the plan's; empty: none. `has_plans`: the title's profile knows of plans. `scaled`: the plan was made for this start's output, and says
// for which (KYTY_RENDER_PRESET_SCALED); the ones in beta/title-profiles are for 2160 lines.
StartPlan ReadStartPlan(const std::string& file, bool has_plans, bool scaled);

// The output height that the text of a plan names: its "render_preset_reference_height", else the " -> HLX <w>x<h>" its first change's name ends
// with (beta/title-profiles/ppsa38500-render-preset.py writes both). 1080, 1440, 1800 or 2160; for anything else 2160.
// After dmorazasanchez's StartupPresetReferenceHeight (his fork, 7cd7f8f1e).
int LinesOfPlan(const std::string& text);

} // namespace Picture::Titles
