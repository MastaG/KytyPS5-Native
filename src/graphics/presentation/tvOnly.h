#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_TVONLY_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_TVONLY_H_

#include "imgui.h"

#include <algorithm>
#include <vector>

namespace Libs::Graphics {

// Marks what is drawn into this list while it lives as meant for the TV alone: it is taken out of what an app gets
// (systemOverlay.cpp). In the background's list that is what would stand in a room's way; in the foreground's the code of a new device. Present thread.
class TvOnly {
public:
	explicit TvOnly(ImDrawList* list): m_list(list), m_first(list->VtxBuffer.Size) {}
	~TvOnly() { s_marked.push_back({m_list, m_first, m_list->VtxBuffer.Size}); }
	TvOnly(const TvOnly&)            = delete;
	TvOnly& operator=(const TvOnly&) = delete;

	static void NewFrame() { s_marked.clear(); }
	static void TakeOut(ImDrawList& list) {
		for (const auto& [of, first, end]: s_marked) {
			for (int i = first; of == &list && i < std::min(end, list.VtxBuffer.Size); i++) {
				list.VtxBuffer[i].col = 0;
			}
		}
	}

private:
	struct Marked {
		const ImDrawList* list;
		int               first, end; // vertices: the first, and the one after the last
	};
	ImDrawList* m_list;
	int         m_first;
	static inline std::vector<Marked> s_marked; // of this frame
};

// The sheet behind a card or a dialog, which darkens the game. In the room it would be a black sheet in front of the title's picture, and the cards are
// solid without it.
inline void DimBehind(ImDrawList* background, ImVec2 display, int alpha) {
	const TvOnly mark(background);
	background->AddRectFilled({0.0f, 0.0f}, display, IM_COL32(0, 0, 0, alpha));
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_TVONLY_H_
