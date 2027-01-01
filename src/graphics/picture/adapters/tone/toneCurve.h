// A tone curve of Kyty's for a game that makes its own with the numbers of the ACES output transforms.
//
// Such a game has one compute pass that writes a table: scene colour in, light on the screen out. Its shader knows two forms of the curve in the middle,
// the one of ACES 1.1 and later (made for the screen's peak) and the older one (made for a cinema), and takes the numbers of both from a block of settings.
// So another curve needs no shader: the older form is two rows of ten numbers, and they can be chosen so that it follows any smooth curve.
//
// Vanilla+ is by Musa Haji, for RenoDX (github.com/clshortfuse/renodx, MIT; LICENSES/THIRD-PARTY.md): the older ACES curve as films and most games of the
// last generation were graded for, with its top drawn up to the screen's peak. The maths of it is his; the fit into the game's own form is Kyty's.
#pragma once
#include <array>
#include <optional>

namespace Picture::Adapters::Tone {

struct ScreenTone { // what the game's settings say
	double peak      = 0; // nits
	double reference = 0; // nits, where it puts the middle grey of the scene (0.18)
	double surround  = 1; // the exponent on the luminance for the light around the screen

	bool operator==(const ScreenTone&) const = default;
};

struct CurvePoint {
	double x = 0, y = 0;
};
// The older form: between the points a quadratic B-spline over log10, seven pieces a side; straight lines (over log10) outside.
struct CurveNumbers {
	std::array<double, 10> low {}, high {};
	CurvePoint             min, mid, max;
	double                 slope_low = 0, slope_high = 0;
	double                 scale = 1; // on the result, before the exponent: then it is in nits
};

// Nothing: no curve can be made for such a screen.
std::optional<CurveNumbers> VanillaPlus(const ScreenTone& screen);

// The curve itself, before the fit, in nits: `x` is a grey of the scene. And what the game's shader makes of the numbers. (What the tests compare.)
double VanillaPlusNits(double x, const ScreenTone& screen);
double NitsOf(const CurveNumbers& numbers, double x, double surround);

// A value of the shader's result, before `scale`, that comes out as `nits`.
double BeforeScale(double nits, const CurveNumbers& numbers, double surround);

} // namespace Picture::Adapters::Tone
