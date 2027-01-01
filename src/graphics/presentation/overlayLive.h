#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLIVE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLIVE_H_

#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/overlayRules.h"

#include <cstdlib>
#include <string>

struct ImDrawList;
struct ImFont;

// The performance overlay by overlayRules.h, overlayLayout.h and overlayPaint.h, fed while a title runs. It stands in the place of the former one in
// performanceOverlay.cpp, which stays the door to both; KYTY_OVERLAY_NEW=0 (read once) brings that one back.
namespace Libs::Graphics::OverlayLive {

[[nodiscard]] inline bool Chosen() noexcept { // (in the header: test programs link the door alone)
	static const bool chosen = [] {
		const char* e = std::getenv("KYTY_OVERLAY_NEW");
		return e == nullptr || e[0] != '0';
	}();
	return chosen;
}

// It is shown, after a time in which it was not and nothing was counted.
void Begin();
// A picture was given to the display at `at` (Picture::MonoSec, the presenter's own). Not for one that is only shown again.
void Presented(double at, OverlayRules::PictureKind kind, bool hdr);
// The generated one that was given last was finished by the GPU at `at`, for a pacing that gives it away before: the display has it from then on, not from when it was given.
void Finished(double at);
void Flipped(double at); // the title gave a frame

// The narrow font that the design was measured with. Without it the menu's is used, and everything is a tenth wider.
void AddFont();

struct Corner {
	float right = 0, bottom = 0;
};
// Between ImGui::NewFrame() and Render(), on the present thread. The lower right corner of what is drawn at the top of the display; at the bottom: 0.
Corner Draw(vk::Extent2D extent, OverlayRules::Level level, int percent, OverlayRules::Position position); // `percent`: one of OverlayRules::SCALES

// The same for an app in a headset where it has another position in front of the title than on the display. Into `list`, which has nothing else.
Corner DrawForHeadset(ImDrawList& list, vk::Extent2D extent, OverlayRules::Level level, int percent, OverlayRules::Position position);

// The same for an app that hangs it at a hand, a sleeve or an edge of the view (OverlayRules::Place::docked), where one of the design's lengths is `mm` at 100 %. Into `list`, which has nothing else, from `top` pixels down. What it covers, with its shadow;
// without a width: nothing. The same for all that a level says, and so is how wide it is there.
struct Docked {
	float x = 0, y = 0, width = 0, height = 0;
	float width_mm = 0;
};
Docked DrawDocked(ImDrawList& list, vk::Extent2D extent, OverlayRules::Level level, int percent, float mm, float top);

// What gameMenu.cpp knows of the picture.
struct PictureNow {
	int                   render_h = 0; // 0: not known
	bool                  up_to    = false;
	std::string           upscaler;
	int                   output_h = 0;
	bool                  stretched = false; // to that size, by the game's last pass: its own upscaler runs, and does not upscale
	OverlayRules::Feature feature;
	int                   now_h = 0; // where it changes: the last picture's; 0: not seen
};

} // namespace Libs::Graphics::OverlayLive

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLIVE_H_
