#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYSTATES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYSTATES_H_

#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/framegen/generators.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/titles/ownUpscaler.h"
#include "graphics/picture/upscale/upscalers.h"
#include "graphics/presentation/overlayRules.h"

#include <string>

// How the upscaler and the frame generation run beside what was asked for, as the performance overlay names it: in a few words. The
// states come from states; a reason that exists only as the menu's sentence is found by that sentence, and one that is not known here is left out.
namespace Libs::Graphics::OverlayRules {

[[nodiscard]] const char* ShortName(Picture::Upscale::Kind upscaler); // "FSR 4"; the game's own: empty
[[nodiscard]] const char* LongName(Picture::Upscale::Kind upscaler);  // "FSR 4 Lite"
[[nodiscard]] const char* ShortName(Picture::FrameGen::Maker maker);  // "MAKO"

// The menu's reason in one to three words: "no memory"; empty: not one that is known here.
[[nodiscard]] std::string ShortReason(const std::string& why);

// `fallback`: the row's, null when it runs as asked.
[[nodiscard]] Feature UpscalerFeature(Picture::Upscale::Kind asked, const Picture::Control::Fallback* fallback);
// The upscaler that runs, by its long name; empty: the game's own, or none.
[[nodiscard]] std::string UpscalerThatRuns(Picture::Upscale::Kind asked, const Picture::Control::Fallback* fallback);

// The title's own, while none of Kyty's is chosen: "TAA (game)", "Game" when it is not known. `said`: its title-defaults file's word, which wins.
// `fallback`: the row's. "plain scaling" where the title has none to go back to.
[[nodiscard]] std::string GameUpscalerText(Picture::Titles::OwnUpscaler found, const std::string& said, const Picture::Control::Fallback* fallback);

struct FrameGenFacts {
	Picture::FrameGen::Mode    chosen = Picture::FrameGen::Mode::Off;
	Picture::FrameGen::Machine now;
	const Picture::Control::Fallback* row     = nullptr; // "framegen": it failed, or the title has no way in
	const Picture::Control::Fallback* cadence = nullptr; // "framegen_cadence": the title takes the other one only
	const Picture::Control::Fallback* pause   = nullptr; // "framegen_pause"
	const Picture::Control::Fallback* inputs  = nullptr; // "framegen_inputs": it runs, and the frames do not suit it
	const Picture::Control::Fallback* room    = nullptr; // "framegen_room": the display has no refresh for generated pictures
	double                     limit = 0, refresh_hz = 0; // Machine's
};
[[nodiscard]] Feature FrameGenFeature(const FrameGenFacts& facts);

} // namespace Libs::Graphics::OverlayRules

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYSTATES_H_
