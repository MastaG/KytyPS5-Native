#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_

#include <atomic>
#include <cstdlib>

// The "Pause in menu" row (BC250 gaps.md G93): while Kyty's Home menu is up the title is told the
// system UI covers it (libSystemService) and that its controller was taken (window.cpp marks the pad samples), as a
// console does while its own menu is up. A title that checks either pauses itself; nothing is frozen by Kyty.
// It is told the same while a menu of the system lies over it at an app of KytyLink's (Covers), and there of that app's
// controllers alone (AppPad::Intercepted).
// On unless KYTY_MENU_PAUSE=0 at start; the Home menu's row (Console tab) changes it while the game runs and keeps the
// choice for every game (menuEveryGame.h). Header only: the libs and the window read it without a link dependency.
namespace Libs::Graphics::MenuPause {

inline constexpr bool    kDefault = true;
inline std::atomic<int> g_on {-1}; // -1: the environment not read yet

[[nodiscard]] inline bool On() noexcept {
	int v = g_on.load(std::memory_order_relaxed);
	if (v < 0) {
		const char* e   = std::getenv("KYTY_MENU_PAUSE");
		int         exp = -1;
		g_on.compare_exchange_strong(exp, (e != nullptr && e[0] != '\0' ? !(e[0] == '0' && e[1] == '\0') : kDefault) ? 1 : 0);
		v = g_on.load(std::memory_order_relaxed);
	}
	return v == 1;
}

inline void Set(bool on) noexcept {
	g_on.store(on ? 1 : 0, std::memory_order_relaxed);
}

// An app of KytyLink's that is a player says that a menu of its own system lies over the title there (link/host.cpp).
inline std::atomic<bool> g_covered_there {false};

// The title is to be told that the system covers it. `menu_open`: GameMenuOpen.
[[nodiscard]] inline bool Covers(bool menu_open) noexcept {
	return On() && (menu_open || g_covered_there.load(std::memory_order_relaxed));
}

} // namespace Libs::Graphics::MenuPause

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUPAUSE_H_ */
