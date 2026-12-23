// What a value in the menu file means: the upscaler and frame generation by name, the one Sharpening scale, a former render preset as a size.
#pragma once
#include "loader/renderResolution.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Picture::Control {

// The options of the Upscaler and Frame generation rows, in the catalog's order: a number is a place in the row. Files hold their keys, never
// the numbers.
enum class UpscalerKind : uint8_t {
	Game,
	Fsr3,    // FidelityFX FSR 3.1, in this process
	Hlx,     // HLX FSR 4, in the helper (upscale/helperProcess.h)
	HlxFull, // the same with its larger network
	HlxDlss, // HLX DLSS, in the helper
	Count
};
enum class FrameGenMode : uint8_t {
	Off,
	Fsr3,        // one generated frame for each real one; the game runs at half the refresh rate
	Fsr3Dynamic, // only for the refreshes the game misses
	Mako,        // MAKO FG by Eugenio Segala, as Fsr3
	MakoDynamic, // the same, as Fsr3Dynamic
	Count
};
constexpr bool IsMako(FrameGenMode mode) { return mode == FrameGenMode::Mako || mode == FrameGenMode::MakoDynamic; }
// One computed frame after each of the game's, whatever its rate.
constexpr bool IsDouble(FrameGenMode mode) { return mode == FrameGenMode::Fsr3 || mode == FrameGenMode::Mako; }
enum class Source : uint8_t { Standard, Pssr };

// The labels the player reads.
const char* UpscalerName(UpscalerKind upscaler);
const char* FrameGenName(FrameGenMode mode);
// The keys in the menu file, the env file and the title defaults.
const char*  UpscalerKey(UpscalerKind upscaler);
const char*  FrameGenKey(FrameGenMode mode);
UpscalerKind UpscalerOfKey(const std::string& key); // anything unknown, and "auto" (which starts with it): the game's own
FrameGenMode FrameGenOfKey(const std::string& key); // anything unknown: Off; "auto", once the game is slow: Fsr3

// Sharpening is one scale in steps: -1 Game (Kyty leaves it alone), 0 Off, 1..10. Two former keys had scales of their own.
int         SharpenOf(const std::string& value); // "game" -1, "off" 0, "1".."10"; else -1
std::string SharpenValue(int s);
int         SharpenFromUpscalerSharpness(const std::string& value); // KYTY_UPSCALER_SHARPNESS: game | off | 0.1 .. 1.0
int         SharpenFromPostFx(int v);                               // KYTY_POSTFX_SHARPEN: 0..100; 0 is Game (no CAS)
// The step at start: KYTY_SHARPEN when set, else the former keys as MigrateMenu (menuFile.h) moves them: KYTY_UPSCALER_SHARPNESS with a
// Kyty upscaler or alone, else KYTY_POSTFX_SHARPEN; -1 without any. Null: not set.
int         StartSharpen(const char* sharpen, const char* upscaler, const char* up_sharpness, const char* postfx);
// Where a step goes, for the log: "game", "off", "upscaler" (a Kyty upscaler's own) or "cas" (PostFx's, with the game's upscaler).
const char* SharpenTarget(int step, bool kyty_upscaler);
int         PostFxSharpen(int sharpen); // the CAS strength (0..100) of a step without a Kyty upscaler

// The render choice a former render preset (KYTY_UPSCALE_PRESET) comes to: its height at the 4K output, as a Scale step of the PS5 render
// height `ps5_h` where that is exact, else Fixed. Default for an unknown preset.
RenderResolution::Choice PresetChoice(const std::string& preset, int ps5_h, const std::vector<int>& scales);

} // namespace Picture::Control
