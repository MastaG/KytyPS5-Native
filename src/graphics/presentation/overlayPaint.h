#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYPAINT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYPAINT_H_

#include "graphics/presentation/overlayLayout.h"
#include "imgui.h"

// Paints what overlayLayout.h has arranged, with ImGui's draw list alone: no window, nothing kept.
namespace Libs::Graphics::OverlayRules {

// All that is painted, as it was at one moment: painted again it is the same, so the display's own image of it is not drawn anew.
struct Painting {
	Arranged  arranged;
	Graph     in_head, in_rows;
	Rest::Off off;
};
[[nodiscard]] Painting Compose(const Judge& judge, const Figures& figures, Level level, const Measure& measure, const Place& place = {});
// The graph alone as it is now, the rest of the painting as it was. False: it has none.
bool MoveGraph(Painting& painting, const Judge& judge, const Measure& measure);

[[nodiscard]] float TextWidth(ImFont* font, std::string_view text, float size); // `size`: the font's em
// `scale`: pixels for one of 1080 lines. The lower right corner, without the shadow.
ImVec2 Paint(ImDrawList* draw, const Painting& painting, ImFont* font, float scale);

} // namespace Libs::Graphics::OverlayRules

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYPAINT_H_
