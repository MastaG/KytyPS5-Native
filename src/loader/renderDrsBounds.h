#ifndef KYTY_LOADER_RENDER_DRS_BOUNDS_H_
#define KYTY_LOADER_RENDER_DRS_BOUNDS_H_

#include "loader/renderResolution.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// The Render resolution rows' backend for titles that run Unreal Engine's dynamic resolution (renderDrsBounds.cpp,
// kTitles: Saros 01.005.002, PPSA07631; PPSA10112 01.000.001; PPSA13195 01.014.001): the engine's bounds (r.DynamicRes.MinScreenPercentage /
// MaxScreenPercentage, percent of the 3840x2160 output per axis) get the chosen values. Live: the engine reads them every frame (a larger maximum reallocates its scene buffers once).
// Inactive unless the executable's bytes match what was analysed; nothing is written until a Scale, Fixed or floor
// choice is made, and not before the game's own device profile has set the bounds (PPSA07631: 41.666 / 60; PPSA10112:
// 60 / 100). KYTY_RENDER_DRS_BOUNDS=0 turns
// the backend off; KYTY_RENDER_DRS_LOCK=1 (diagnostic) sets the minimum to the maximum (one fixed size).
namespace Loader::RenderDrsBounds {

constexpr double kGameMin = 41.666; // PPSA07631's PS5 device profile's bounds (percent); another title's: Info
constexpr double kGameMax = 60.0;

struct Info {
	int    status = 0;        // 1 active; -1 Saros of another version (the rows say so); 0 not this game
	bool   ready  = false;    // the device profile's bounds were seen (the game's values are known)
	int    opmode = -1;       // r.DynamicRes.OperationMode (2: on regardless of the user setting); -1 not read
	double min = 0, max = 0;  // the bounds now (game thread's), percent of output_h; 0 not read
	bool   held = false;      // Kyty's bounds are in place
	int    kind = 0, value = 0, floor_h = 0; // the choice in effect (RenderResolution::Kind, its value, its floor)
	double game_min = kGameMin, game_max = kGameMax; // the title's own bounds (its device profile's), percent
	int    upsampling = -1; // r.TemporalAA.Upsampling as last read (-1: the title has none here, or not read yet)
	bool   target     = false;    // the title takes an upscale target here (kTitles' secondary_obj; not switched off)
	int    output_h   = 2160;     // the height the TAA step writes at now (the Upscale to row's with a Kyty upscaler)
};

// After the executable is mapped and relocated (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice now (RenderResolution::Kind, its value, its floor height or 0): Scale / Fixed set the upper bound, a floor
// the lower one; Game / Default without a floor give the game's back.
void Request(int kind, int value, int floor_h);

// The bounds a choice comes to (percent; {0, 0}: none, the game's). The upper bound: Fixed H: 100 H / 2160; Scale N:
// the game's maximum times N / 100; Game / Default: the game's maximum (`game_max`; the defaults are PPSA07631's). The lower bound: the floor height's
// (100 F / 2160), or the game's minimum (41.666) without one; never above the upper bound. Until 2026-12-16 Scale
// scaled both bounds (Scale 50 % went down to 450p); the floor is a choice of its own since. The maximum is at most 100;
// `lock`: min = max. A choice's bounds are whole steps of 72 lines, as every size of the table (loader/renderResolution.h); a Scale between
// two takes the nearer, and of two as near the smaller one, for it is a limit.
struct Bounds {
	double min = 0, max = 0;
};
// The engine's bounds for a TAA step that writes at `out_h` instead of the 2160p output (Unreal's secondary screen
// percentage: the bounds are then percentages of that size). `b` is BoundsFor's result, in percent of 2160p ({0, 0}: the
// game's own). The same render heights where they fit; never above `out_h` (an upscaler does not downscale).
// What is written for them: the engine takes the output times this for a size and rounds up, in floats, so that a percentage whose nearest float
// is a hair too large gives one line and one column more (60 % of 2160: 1297). A ten-thousandth less stays inside the same line. 100 stays 100.
constexpr double kUnder = 0.0001;
inline double Under(double percent) {
	return percent > 0 && percent < 100.0 - kUnder ? percent - kUnder : percent;
}
inline Bounds Under(Bounds b) {
	return {Under(b.min), Under(b.max)};
}
inline Bounds BoundsAtOutput(Bounds b, double game_min, double game_max, int out_h) {
	if (out_h <= 0 || out_h >= 2160) return b;
	if (b.max <= 0) b = {game_min, game_max};
	const double k = 2160.0 / out_h;
	b.max = std::min(100.0, b.max * k);
	b.min = std::min(b.max, b.min * k);
	return b;
}

// A title whose TAA step can upscale (Unreal Engine 4's r.TemporalAA.Upsampling; kTitles' upsample_obj, PPSA10112):
// with `on` the cvar is held at 1, so the TAA pass writes at the output size and a Kyty upscaler that replaces it does
// too; without, the game's own value is put back. Called every half second by the upscaler (picture/run/status.cpp
// FallbackTick) for a profile that names the upsampling shader. KYTY_RENDER_DRS_UPSAMPLING=0: never written.
// While it is on, the Upscale to row's height (KYTY_UPSCALE_OUTPUT, one of kReducedOutputs, read at the start) is the size that
// step writes at: r.SecondaryScreenPercentage.GameViewport (kTitles' secondary_obj) is held at 100 * height / 2160,
// the engine stretches from there to the screen, and the bounds are converted (BoundsAtOutput).
void WantUpsampling(bool on);
// The Upscale to row's height now (one of kReducedOutputs; anything else: the 2160p output), for a title with an upscale target
// (State().target): applied at the next tick, the bounds are converted again.
void RequestOutput(int height);

inline Bounds BoundsFor(int kind, int value, bool lock, int floor_h = 0, double game_min = kGameMin, double game_max = kGameMax) {
	constexpr double kOutputH = 2160.0; // UE's percentages are of the output; Kyty reports 3840x2160
	Bounds           b;
	if (kind == 3 && value > 0) { // RenderResolution::Kind::Fixed
		b.max = std::min(100.0, 100.0 * value / kOutputH);
	} else if (kind == 2 && value > 0) { // RenderResolution::Kind::Scale
		constexpr double kStep = 100.0 * RenderResolution::kSizeStep / kOutputH;
		b.max                  = std::min(100.0, std::ceil(game_max * value / 100.0 / kStep - 0.5 - 1e-6) * kStep);
	} else if (floor_h > 0) { // Game / Default with a floor
		b.max = game_max;
	} else {
		return b;
	}
	b.min = std::min(b.max, floor_h > 0 ? 100.0 * floor_h / kOutputH : game_min);
	if (lock) b.min = b.max;
	return b;
}

// A title whose graphics modes each have bounds of their own (kTitles' `modes`): both of the engine's bounds, on the game
// thread and the render thread ({min, max} x {game, render}), are a pair that is neither ours nor the known mode's.
inline bool ForeignMode(const float (&now)[2][2], float ours_min, float ours_max, double game_min, double game_max) {
	const auto near = [](float a, double b) { return std::fabs(static_cast<double>(a) - b) < 0.01; };
	if (now[0][0] != now[0][1] || now[1][0] != now[1][1]) return false; // (half written)
	if (now[0][0] == ours_min || now[1][0] == ours_max) return false;
	return !(near(now[0][0], game_min) && near(now[1][0], game_max));
}

// Whether a title's own FSR 2 is kept off for this start (KYTY_UPSCALER, KYTY_UPSCALER_PROFILE): only for an upscaler of Kyty's that
// has a profile to work with.
inline bool KeepsFsr2Off(const char* upscaler, const char* profile) {
	return upscaler != nullptr && *upscaler != '\0' && std::strcmp(upscaler, "game") != 0 && profile != nullptr && *profile != '\0';
}

} // namespace Loader::RenderDrsBounds

#endif /* KYTY_LOADER_RENDER_DRS_BOUNDS_H_ */
