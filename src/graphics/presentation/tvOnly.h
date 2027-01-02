#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_TVONLY_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_TVONLY_H_

#include "imgui.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace Libs::Graphics {

// Marks what is drawn into this list while it lives as meant for the TV alone: it is taken out of what an app gets
// (systemOverlay.cpp). In the background's list that is what would stand in a room's way; in the foreground's the code of a new device. Present thread.
class TvOnly {
public:
	enum class What : uint8_t {
		All,
		Figures // the performance overlay: only an app that hangs it somewhere else does not get it here (Vr::OverlayEnd::Apart)
	};
	explicit TvOnly(ImDrawList* list, What what = What::All): m_list(list), m_first(list->VtxBuffer.Size), m_what(what) {}
	~TvOnly() { s_marked.push_back({m_list, m_first, m_list->VtxBuffer.Size, m_what}); }
	TvOnly(const TvOnly&)            = delete;
	TvOnly& operator=(const TvOnly&) = delete;

	static void NewFrame() { s_marked.clear(); }
	// It is out as long as this lives: the next app may be one that gets it.
	class Out {
	public:
		Out() = default;
		~Out() {
			for (; !m_was.empty(); m_was.pop_back()) { // (the last first: one that was taken twice has its own colour in the first)
				m_was.back().list->VtxBuffer[m_was.back().at].col = m_was.back().color;
			}
		}
		Out(const Out&)            = delete;
		Out& operator=(const Out&) = delete;

		void Take(ImDrawList& list, What what = What::All) {
			for (const auto& [of, first, end, is]: s_marked) {
				for (int i = first; of == &list && is == what && i < std::min(end, list.VtxBuffer.Size); i++) {
					m_was.push_back({&list, i, std::exchange(list.VtxBuffer[i].col, 0)});
				}
			}
		}

	private:
		struct Was {
			ImDrawList* list;
			int         at;
			ImU32       color;
		};
		std::vector<Was> m_was;
	};

private:
	struct Marked {
		const ImDrawList* list;
		int               first, end; // vertices: the first, and the one after the last
		What              what;
	};
	ImDrawList* m_list;
	int         m_first;
	What        m_what;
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
