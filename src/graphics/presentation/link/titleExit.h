#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_TITLEEXIT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_TITLEEXIT_H_

#include "graphics/presentation/link/link.h"

#include <cstdint>

namespace Libs::Link {

// The title has called exit by itself.
struct TitleExit {
	int     status     = 0;
	bool    user_left  = false; // by Kyty's menu, a moment before
	int64_t picture_ms = -1;    // so long ago it showed its first picture; -1: none
	int64_t press_ms   = -1;    // and somebody pressed something in it; -1: nobody
};

struct WhyEnded {
	Ends        how;
	const char* because; // for the log
};

// Whoever is asked by a title's own menu and leaves has pressed something just before; the title may save first.
inline constexpr int64_t PRESS_COUNTS_MS = 30000;
// A title that gives up at its start does so within its logos, and players press buttons through those. Nobody is in its menu and out again by then.
inline constexpr int64_t STARTS_MS = 60000;

// The status alone does not tell a player's wish from a title that gives up. An app says nothing about the first and says that it ended about the second: when in doubt it is that.
[[nodiscard]] constexpr WhyEnded HowItEnded(const TitleExit& exit) {
	if (exit.user_left) {
		return {Ends::Quit, "the player left by Kyty's menu"};
	}
	if (exit.status != 0) {
		return {Ends::Failed, "it says that it failed"};
	}
	if (exit.picture_ms < 0) {
		return {Ends::NotKnown, "it had not shown a picture yet"};
	}
	if (exit.picture_ms < STARTS_MS) {
		return {Ends::NotKnown, "its first picture was less than a minute ago"};
	}
	if (exit.press_ms < 0 || exit.press_ms > PRESS_COUNTS_MS) {
		return {Ends::NotKnown, "nobody had pressed anything for half a minute"};
	}
	return {Ends::Quit, "somebody had just pressed something in it"};
}

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_TITLEEXIT_H_
