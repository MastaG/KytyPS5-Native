#ifndef KYTY_LOADER_RENDER_DRS_BOUNDS_H_
#define KYTY_LOADER_RENDER_DRS_BOUNDS_H_

#include <algorithm>
#include <cstdint>

// The Render resolution rows' backend for Saros 01.005.002 (PPSA07631; renderDrsBounds.cpp): Unreal Engine's dynamic
// resolution bounds (r.DynamicRes.MinScreenPercentage / MaxScreenPercentage, percent of the 3840x2160 output per axis)
// get the chosen values. Live: the engine reads them every frame (a larger maximum reallocates its scene buffers once).
// Inactive unless the executable's bytes match what was analysed; nothing is written until a Scale or Fixed choice is
// made, and not before the game's own device profile has set the bounds (41.666 / 60). KYTY_RENDER_DRS_BOUNDS=0 turns
// the backend off; KYTY_RENDER_DRS_LOCK=1 (diagnostic) sets the minimum to the maximum (one fixed size).
namespace Loader::RenderDrsBounds {

constexpr double kGameMin = 41.666; // the PS5 device profile's bounds (percent)
constexpr double kGameMax = 60.0;

struct Info {
	int    status = 0;        // 1 active; -1 Saros of another version (the rows say so); 0 not this game
	bool   ready  = false;    // the device profile's bounds were seen (the game's values are known)
	int    opmode = -1;       // r.DynamicRes.OperationMode (2: on regardless of the user setting); -1 not read
	double min = 0, max = 0;  // the bounds now (game thread's), percent; 0 not read
	bool   held = false;      // Kyty's bounds are in place
	int    kind = 0, value = 0; // the choice in effect (RenderResolution::Kind, its value)
};

// After the executable is mapped and relocated (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice now (RenderResolution::Kind, its value): Scale / Fixed set the bounds, Game / Default give the game's back.
void Request(int kind, int value);

// The bounds a choice comes to (percent; {0, 0}: none, the game's). Fixed H: max = 100 H / 2160, min = the game's min
// or less; Scale N: both bounds times N / 100. The maximum is at most 100; `lock`: min = max.
struct Bounds {
	double min = 0, max = 0;
};
inline Bounds BoundsFor(int kind, int value, bool lock) {
	constexpr double kOutputH = 2160.0; // UE's percentages are of the output; Kyty reports 3840x2160
	Bounds           b;
	if (kind == 3 && value > 0) { // RenderResolution::Kind::Fixed
		b.max = std::min(100.0, 100.0 * value / kOutputH);
		b.min = std::min(kGameMin, b.max);
	} else if (kind == 2 && value > 0) { // RenderResolution::Kind::Scale
		b.max = std::min(100.0, kGameMax * value / 100.0);
		b.min = std::min(b.max, kGameMin * value / 100.0);
	} else {
		return b;
	}
	if (lock) b.min = b.max;
	return b;
}

} // namespace Loader::RenderDrsBounds

#endif /* KYTY_LOADER_RENDER_DRS_BOUNDS_H_ */
