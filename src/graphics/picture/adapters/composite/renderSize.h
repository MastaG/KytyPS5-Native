// The render size when the upscaler works at the game's last pass: it is made for one size, and the game may change to another.
#pragma once
#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Composite {

// Sizes are levels of the grid that the render presets use; a size that is none is below 0. The upscaler has to start again for another
// size, so it follows only what lasts. The frames' lock is held, except where it says any thread.
class RenderSizeFollower {
public:
	// The start has written two sizes, one for each of the game's display modes: `seen` shows which mode is on. The level to go to, if it is
	// another than `current`.
	static std::optional<int> AmongWritten(int seen, int current, std::pair<int, int> written);

	// The player has changed the render size in the game. Followed after kFramesToFollow frames of it in a row, if it is at or below the
	// size the upscaler writes (level `highest`) and the TAA works at it throughout (`whole`).
	static constexpr unsigned kFramesToFollow = 30;
	std::optional<int>        Live(int seen, int current, int highest, bool whole);

	// A frame of a size the upscaler was not made for goes without it. After kFramesToSay of them in a row the player is told. The row ends
	// with a frame of the right size, taken or not, and while the game's passes are not checked yet.
	static constexpr unsigned kFramesToSay = 120;
	void                      Refused(Size render);
	void                      EndRefusals();
	Size                      RefusedSize() const;                 // any thread; 0 x 0: nothing to tell
	void                      ForgetRefused() { told_.store(0); } // any thread: the player has chosen anew

private:
	int                   candidate_ = -1;
	unsigned              seen_      = 0; // frames of it in a row
	unsigned              refused_   = 0; // frames in a row
	std::atomic<uint32_t> told_ {0};      // width << 16 | height
};

} // namespace Picture::Adapters::Composite
