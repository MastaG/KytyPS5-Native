#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_POSTFX_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_POSTFX_H_

#include <cstdint>
#include <string>

// Post-processing of the final frame (window/postFxPass.cpp draws it): sharpening (AMD CAS), debanding, colour
// adjust and a 3D LUT. Off unless a value is set. The values are read once from the environment
// (KYTY_POSTFX_SHARPEN, ..._DEBAND, ..._SATURATION, ..._VIBRANCE, ..._CONTRAST, ..._GAMMA, ..._BRIGHTNESS,
// ..._LUT_MIX, and KYTY_POSTFX_LUT, the .cube file), changed live from the Home menu's Picture page and kept in the
// game's menu file (SaveLines).
namespace Libs::Graphics::PostFx {

enum class Value : uint8_t { Sharpen, Deband, Saturation, Vibrance, Contrast, Gamma, Brightness, LutMix, Count };

struct Range {
	int min, max, neutral, step;
};

[[nodiscard]] Range       RangeOf(Value v);
[[nodiscard]] const char* EnvName(Value v);
[[nodiscard]] int         Get(Value v);
void                      Set(Value v, int value); // clamped to the range
void                      Reset();                 // every value neutral
// A value is not neutral (the LUT's strength counts only with a LUT file named).
[[nodiscard]] bool        Active();
[[nodiscard]] const std::string& LutPath(); // KYTY_POSTFX_LUT, empty: none
// The NAME=VALUE lines for the menu file: every value that is not neutral, and the LUT's strength whenever a LUT is
// named (its strength 0 turns a LUT the run script names off).
[[nodiscard]] std::string SaveLines();

} // namespace Libs::Graphics::PostFx

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_POSTFX_H_ */
