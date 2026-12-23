// Diagnostics of a game's dynamic resolution, each for whoever looks for its controller in a new executable: who writes the render size, what
// lies around it, and what happens when it is changed by hand. All are off unless a switch asks for them.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace Picture::Titles {

struct DrsSwitches {
	std::optional<uint64_t>                watch;    // log who writes the render size; the address, or 0 for the profile's
	unsigned                               dump = 0; // the controller's memory for this many frames, then every 600th
	std::optional<std::pair<float, float>> scale;    // hold its scale between these two
	std::optional<Size>                    render;   // write this render size
};

// The frames of a title, seen on the game's thread at the start of its own FSR 3.
class DrsDiagnostics {
public:
	explicit DrsDiagnostics(const DrsSwitches& switches): switches_(switches) {}

	void Before(const NativeUpscaler::Profiles::TitleProfile& title); // before the player's level is written
	void After(const NativeUpscaler::Profiles::TitleProfile& title);  // after it: what is held by hand goes over it

private:
	void DumpAround(const NativeUpscaler::Profiles::TitleProfile& title) const;
	void DumpTable(const NativeUpscaler::Profiles::TitleProfile& title) const;

	const DrsSwitches switches_;
	unsigned          frames_ = 0;
};

// The two floats at a guest address, once a second for ten minutes, on a thread of its own: which exposure a game's upscaler reads.
void ProbeFloats(uint64_t address);

} // namespace Picture::Titles
