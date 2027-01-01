#include "graphics/picture/adapters/tone/toneCurve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace Picture::Adapters::Tone {
namespace {
constexpr double kGrey = 0.18;
constexpr double kSmallest = 6.103515625e-05; // what the shader takes the logarithm of where there is nothing
// The older ACES curve for a cinema: from kBlack to kWhite nits, the middle grey at kMid.
constexpr double kBlack = 0.02, kWhite = 48.0, kMid = 4.8;
constexpr double kStopsUp = 6.5;                          // where it reaches kWhite
constexpr double kFarNits = 1e4, kFarStops = 18.0;        // the same for the brightest screen there can be
constexpr double kStopsDown = 9.0;                        // the fit begins here: above it no step of a 10 bit picture differs
constexpr int    kPieces = 7;
constexpr std::array<double, 10> kLow {-1.6989700043, -1.6989700043, -1.4779, -1.2291, -0.8648, -0.4480, 0.00518, 0.4511080334, 0.9113744414, 0.9113744414};
constexpr std::array<double, 10> kHigh {0.5154386965, 0.8470437783, 1.1358, 1.3802, 1.5197, 1.5985, 1.6467, 1.6746091357, 1.6878733390, 1.6878733390};
// Vanilla+: the toe is a power curve down to kToeBlack nits, from 4.5 stops below the middle grey on.
constexpr double kToeBlack = 1e-4, kToeY = 0.02813794, kToeSlope = 1.726351;
constexpr double kToeX = kGrey * 0.04419417382415922;

double Log(double x) { return std::log10(x > 0 ? x : kSmallest); }
double Stops(double n) { return kGrey * std::pow(2.0, n); }
// The brightest scene value in the game's table: 14 stops over 1024 steps, black at step 428 of 1023.
double TopStops() {
	constexpr double black = 428.0 / 1023.0;
	return std::log2(std::pow(2.0, 14.0 * (1.0 - black)) - std::pow(2.0, -14.0 * black));
}

struct Weights { // of three neighbouring numbers
	size_t first;
	double w[3];
};
Weights WeightsAt(double lx, double from, double to, int pieces) {
	const double k = pieces * (lx - from) / (to - from);
	const int    j = std::clamp(static_cast<int>(k), 0, pieces - 1);
	const double t = k - j;
	return {static_cast<size_t>(j), {0.5 * t * t - t + 0.5, -t * t + t + 0.5, 0.5 * t * t}};
}
double Spline(double lx, double from, double to, std::span<const double> numbers, int pieces) {
	const auto at = WeightsAt(std::clamp(lx, from, to), from, to, pieces);
	return at.w[0] * numbers[at.first] + at.w[1] * numbers[at.first + 1] + at.w[2] * numbers[at.first + 2];
}

// The first of the two curves, which is the same for every screen (ACES, the reference rendering transform).
double Rendered(double x) {
	constexpr double low[] {-4.0, -4.0, -3.1573765773, -0.4852499958, 1.8477324706, 1.8477324706};
	constexpr double high[] {-0.7185482425, 2.0810307172, 3.6681241237, 4.0, 4.0, 4.0};
	const double     from = std::log10(Stops(-15)), mid = std::log10(kGrey), to = std::log10(Stops(18)), lx = Log(x);
	if (lx <= from) return 1e-4;
	if (lx >= to) return 1e4;
	return std::pow(10.0, lx < mid ? Spline(lx, from, mid, low, 3) : Spline(lx, mid, to, high, 3));
}

// The bright half for a curve that is `mid_slope` steep at the middle grey and `top_slope` at its end, from 0 to 1 over its range.
std::array<double, 10> BrightHalf(double mid_slope, double top_slope) {
	const double cinema = kPieces * (kHigh[1] - kHigh[0]);
	const double rise   = std::max((kPieces - 0.5 * top_slope) / (kPieces - 0.5), top_slope);
	const double part   = std::min((mid_slope - rise) / (cinema - rise), 1.0);
	std::array<double, 10> c {};
	for (size_t i = 0; i < kPieces; i++) c[i] = rise * (static_cast<double>(i) - 0.5) / kPieces * (1 - part) + (kHigh[i] - std::log10(kMid)) * part;
	c[7] = 1 - 0.5 * top_slope / kPieces;
	c[8] = c[9] = 1 + 0.5 * top_slope / kPieces;
	return c;
}

double GreyPart() { return (kMid - kBlack) / (kWhite - kBlack); } // the middle grey in the cinema's range

class Curve {
public:
	explicit Curve(const ScreenTone& s): surround_(s.surround), white_(s.reference / std::pow(GreyPart(), s.surround)) {
		black_                = Cinema(kToeBlack);
		peak_                 = Cinema(s.peak);
		const double peak     = peak_ / kWhite;
		const double stops    = kStopsUp + (kFarStops - kStopsUp) * std::log10(peak) / std::log10(kFarNits / kWhite);
		const double range    = std::log10((kBlack + (kWhite - kBlack) * peak) / kMid);
		const double whole    = std::log10(Rendered(Stops(stops)) / kMid), seen = std::log10(Rendered(Stops(std::min(stops, TopStops()))) / kMid);
		double       top      = 0; // the slope at the table's end, where the curve has not come to the peak yet
		if (seen < whole) {
			const auto c  = BrightHalf(whole / range, 0);
			const auto at = WeightsAt(seen, 0, whole, kPieces);
			const double t = kPieces * seen / whole - static_cast<double>(at.first);
			const double a = 0.5 * c[at.first] - c[at.first + 1] + 0.5 * c[at.first + 2], b = c[at.first + 1] - c[at.first];
			top            = (2 * a * t + b) * kPieces * seen / whole;
		}
		high_ = BrightHalf(seen / range, top);
		for (double& c: high_) c = std::log10(kMid) + range * c;
		end_       = std::log10(kMid) + seen;
		toe_power_ = kToeSlope * kToeY / (kToeY - black_);
		sound_     = std::isfinite(range) && range > 0 && std::isfinite(toe_power_) && kToeY > black_ && s.peak > s.reference;
	}
	[[nodiscard]] bool   Sound() const { return sound_; }
	[[nodiscard]] double White() const { return white_; }
	[[nodiscard]] double Peak() const { return peak_; } // as At
	// In the cinema's nits, before scale and exponent.
	[[nodiscard]] double At(double x) const {
		if (x < kToeX) return black_ + (kToeY - black_) * std::pow(std::max(x, 0.0) / kToeX, toe_power_);
		const double lx = Log(Rendered(x)), from = std::log10(Rendered(Stops(-kStopsUp))), mid = std::log10(Rendered(kGrey));
		double       y = lx <= from ? std::log10(kBlack) : lx < mid ? Spline(lx, from, mid, kLow, kPieces) : Spline(lx, mid, end_, high_, kPieces);
		return (std::pow(10.0, y) - kBlack) * kWhite / (kWhite - kBlack);
	}

private:
	[[nodiscard]] double Cinema(double nits) const { return kWhite * std::pow(nits / white_, 1 / surround_); }

	double                 surround_, white_;
	double                 black_ = 0, peak_ = 0, end_ = 0, toe_power_ = 0;
	std::array<double, 10> high_ {};
	bool                   sound_ = false;
};

// The nine numbers of a half whose spline over log10(Rendered(x)) comes nearest to `curve` between two stops: least squares, by Cholesky.
constexpr size_t kUnknown = kPieces + 2;
bool FitHalf(const Curve& curve, double from_stop, double to_stop, std::array<double, 10>* numbers) {
	constexpr int samples = 700;
	const double  from = std::log10(Rendered(Stops(from_stop))), to = std::log10(Rendered(Stops(to_stop)));
	double        a[kUnknown][kUnknown] {}, b[kUnknown] {};
	for (int i = 0; i < samples; i++) {
		const double x  = Stops(from_stop + (to_stop - from_stop) * i / (samples - 1));
		const auto   at = WeightsAt(std::clamp(std::log10(Rendered(x)), from, to), from, to, kPieces);
		const double y  = std::log10(curve.At(x));
		for (size_t r = 0; r < 3; r++) {
			b[at.first + r] += at.w[r] * y;
			for (size_t c = 0; c < 3; c++) a[at.first + r][at.first + c] += at.w[r] * at.w[c];
		}
	}
	for (size_t j = 0; j < kUnknown; j++) {
		for (size_t k = 0; k < j; k++) a[j][j] -= a[j][k] * a[j][k];
		if (!(a[j][j] > 1e-12)) return false;
		a[j][j] = std::sqrt(a[j][j]);
		for (size_t i = j + 1; i < kUnknown; i++) {
			for (size_t k = 0; k < j; k++) a[i][j] -= a[i][k] * a[j][k];
			a[i][j] /= a[j][j];
		}
	}
	for (size_t i = 0; i < kUnknown; i++) {
		for (size_t k = 0; k < i; k++) b[i] -= a[i][k] * b[k];
		b[i] /= a[i][i];
	}
	for (size_t i = kUnknown; i-- > 0;) {
		for (size_t k = i + 1; k < kUnknown; k++) b[i] -= a[k][i] * b[k];
		b[i] /= a[i][i];
	}
	// Such a spline never falls where its numbers do not. The fit alone overshoots a little at the end of a dark screen's curve, which has a corner there.
	const double most = std::log10(curve.Peak());
	for (size_t i = 0; i < kUnknown; i++) {
		const double before = i > 0 ? b[i - 1] : -kFarStops;
		b[i]                = std::max(std::min(b[i], i + 1 < kUnknown ? most : 2 * most - before), before); // (it ends halfway between the last two)
	}
	std::copy_n(b, kUnknown, numbers->begin());
	(*numbers)[kUnknown] = b[kUnknown - 1];
	return std::all_of(numbers->begin(), numbers->end(), [](double v) { return std::isfinite(v); });
}
} // namespace

std::optional<CurveNumbers> VanillaPlus(const ScreenTone& screen) {
	const Curve curve(screen);
	if (!curve.Sound()) return std::nullopt;
	CurveNumbers n;
	if (!FitHalf(curve, -kStopsDown, 0, &n.low) || !FitHalf(curve, 0, TopStops(), &n.high)) return std::nullopt;
	n.min.x = Rendered(Stops(-kStopsDown)), n.mid.x = Rendered(kGrey), n.max.x = Rendered(Stops(TopStops()));
	const double a = std::log10(n.min.x), m = std::log10(n.mid.x), b = std::log10(n.max.x);
	n.min.y     = std::pow(10.0, Spline(a, a, m, n.low, kPieces));
	n.mid.y     = std::pow(10.0, Spline(m, m, b, n.high, kPieces));
	n.max.y     = std::pow(10.0, Spline(b, m, b, n.high, kPieces));
	n.slope_low = (n.low[1] - n.low[0]) * kPieces / (m - a); // as steep as the curve is there
	n.scale     = std::pow(curve.White(), 1 / screen.surround) / kWhite;
	return n;
}

double VanillaPlusNits(double x, const ScreenTone& screen) {
	const Curve curve(screen);
	return curve.White() * std::pow(curve.At(x) / kWhite, screen.surround);
}

double NitsOf(const CurveNumbers& n, double x, double surround) {
	const double lx = Log(Rendered(x)), a = std::log10(n.min.x), m = std::log10(n.mid.x), b = std::log10(n.max.x);
	double       y = 0;
	if (lx <= a) {
		y = std::log10(n.min.y) + n.slope_low * (lx - a);
	} else if (lx < m) {
		y = Spline(lx, a, m, n.low, kPieces);
	} else if (lx < b) {
		y = Spline(lx, m, b, n.high, kPieces);
	} else {
		y = std::log10(n.max.y) + n.slope_high * (lx - b);
	}
	return std::pow(n.scale * std::pow(10.0, y), surround);
}

double BeforeScale(double nits, const CurveNumbers& numbers, double surround) { return std::pow(std::max(nits, 0.0), 1 / surround) / numbers.scale; }

} // namespace Picture::Adapters::Tone
