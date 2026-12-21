#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_

#include <atomic>
#include <cstdlib>

// The "Pause in menu" row (BC250 gaps.md G93): while Kyty's Home menu is up the title is told the
// system UI covers it (libSystemService) and that its controller was taken (window.cpp marks the pad samples), as a
// console does while its own menu is up. A title that checks either pauses itself; nothing is frozen by Kyty.
// Off unless KYTY_MENU_PAUSE=1 at start; the Home menu's row (Console tab) changes it while the game runs and keeps the
// choice in the menu file for the next start. Header only: the libs and the window read it without a link dependency.
namespace Libs::Graphics::MenuPause {

inline std::atomic<int> g_on {-1}; // -1: the environment not read yet

[[nodiscard]] inline bool On() noexcept {
	int v = g_on.load(std::memory_order_relaxed);
	if (v < 0) {
		const char* e   = std::getenv("KYTY_MENU_PAUSE");
		int         exp = -1;
		g_on.compare_exchange_strong(exp, e != nullptr && e[0] == '1' && e[1] == '\0' ? 1 : 0);
		v = g_on.load(std::memory_order_relaxed);
	}
	return v == 1;
}

inline void Set(bool on) noexcept {
	g_on.store(on ? 1 : 0, std::memory_order_relaxed);
}

} // namespace Libs::Graphics::MenuPause

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_ */
