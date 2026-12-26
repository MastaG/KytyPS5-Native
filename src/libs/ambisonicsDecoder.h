#ifndef LIBS_AMBISONICSDECODER_H_
#define LIBS_AMBISONICSDECODER_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

// Decodes an ambisonics scene (ACN, SN3D, order 1 to 5) to loudspeakers: "all-round" decoding. The
// scene is decoded with max-rE weights to a dense, even set of directions over the whole sphere,
// and each direction is panned to the real speakers (VBAP). Speakers that a layout lacks above and
// below are imagined there; what they would play is spread evenly over the real ones, so that a
// sound overhead is not lost on a flat layout.
namespace Libs::Audio::Ambisonics {

constexpr int MAX_ORDER    = 5;
constexpr int MAX_CHANNELS = (MAX_ORDER + 1) * (MAX_ORDER + 1);

enum class Layout {
	Surround71, // FL FR C LFE BL BR SL SR
	NeuralX, // as Surround71, for a receiver whose DTS Neural:X upmixer makes the height speakers
};

// Neural:X moves what the front and back speaker of one side play alike to the height speaker of
// that side, and leaves the side channels and the front and back pairs alone (measured on a Denon
// AVR-S760H with 5.1.2 speakers: 0.45 of the front's amplitude in the back is lifted most
// completely). Heights are panned to slots of their own and then folded so.
constexpr int    SLOTS             = 10; // the 8 channels, height left, height right
constexpr double HEIGHT_FRONT_GAIN = 0.894427191;
constexpr double HEIGHT_BACK_GAIN  = 0.447213595;

using Table = std::array<std::array<float, 8>, MAX_CHANNELS>; // [ACN channel][speaker]

struct Vec {
	double x, y, z; // front, left, up
};

inline Vec Direction(double azimuth_deg, double elevation_deg) {
	const double a = azimuth_deg * M_PI / 180.0;
	const double e = elevation_deg * M_PI / 180.0;
	return {std::cos(e) * std::cos(a), std::cos(e) * std::sin(a), std::sin(e)};
}

inline double Dot(const Vec& a, const Vec& b) {
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec Cross(const Vec& a, const Vec& b) {
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Real spherical harmonics of a direction, ACN order, SN3D, without the Condon-Shortley phase.
inline std::array<double, MAX_CHANNELS> Harmonics(const Vec& d) {
	std::array<double, MAX_CHANNELS> out {};
	const double                     azimuth = std::atan2(d.y, d.x);
	const double                     s       = std::clamp(d.z, -1.0, 1.0);
	const double                     c       = std::sqrt(std::max(0.0, 1.0 - s * s));
	double                           p[MAX_ORDER + 1][MAX_ORDER + 1] {};
	p[0][0] = 1.0;
	for (int m = 1; m <= MAX_ORDER; m++) {
		p[m][m] = p[m - 1][m - 1] * (2 * m - 1) * c;
	}
	for (int m = 0; m <= MAX_ORDER; m++) {
		for (int l = m + 1; l <= MAX_ORDER; l++) {
			p[l][m] =
			    ((2 * l - 1) * s * p[l - 1][m] - (l >= m + 2 ? (l + m - 1) * p[l - 2][m] : 0.0)) /
			    (l - m);
		}
	}
	for (int l = 0; l <= MAX_ORDER; l++) {
		for (int m = 0; m <= l; m++) {
			double ratio = 1.0; // (l - m)! / (l + m)!
			for (int i = l - m + 1; i <= l + m; i++) {
				ratio /= i;
			}
			const double n     = std::sqrt((m == 0 ? 1.0 : 2.0) * ratio) * p[l][m];
			out[l * l + l + m] = n * std::cos(m * azimuth);
			if (m > 0) {
				out[l * l + l - m] = n * std::sin(m * azimuth);
			}
		}
	}
	return out;
}

inline double Legendre(int l, double x) {
	double a = 1.0;
	double b = x;
	if (l == 0) {
		return a;
	}
	for (int i = 2; i <= l; i++) {
		const double next = ((2 * i - 1) * x * b - (i - 1) * a) / i;
		a                 = b;
		b                 = next;
	}
	return b;
}

struct Speaker {
	Vec direction;
	int slot; // -1: imagined; 8 and 9: the heights of Layout::NeuralX
};

inline std::vector<Speaker> Speakers(Layout layout) {
	std::vector<Speaker> s;
	s = {{Direction(30, 0), 0},  {Direction(-30, 0), 1},  {Direction(0, 0), 2},
	     {Direction(135, 0), 4}, {Direction(-135, 0), 5}, {Direction(90, 0), 6},
	     {Direction(-90, 0), 7}};
	s.push_back({Direction(0, -90), -1});
	if (layout == Layout::NeuralX) {
		s.push_back({Direction(70, 50), 8});
		s.push_back({Direction(-70, 50), 9});
	} else {
		s.push_back({Direction(0, 90), -1});
	}
	return s;
}

// Speaker gains of a sound from one direction, unit power. Where four speakers share a plane both
// ways of cutting it in two are averaged, which keeps left and right alike.
inline std::array<double, SLOTS> Pan(const std::vector<Speaker>& speakers, const Vec& d) {
	constexpr double          EPS = 1e-7;
	std::array<double, SLOTS> out {};
	const size_t              n = speakers.size();
	const bool                heights =
	    std::any_of(speakers.begin(), speakers.end(), [](const Speaker& s) { return s.slot >= 8; });
	// What an imagined speaker would play goes to these. With Neural:X not to the back pair: alike
	// in front and back, a sound from below would come from above.
	const auto real = [heights](const Speaker& s) {
		return s.slot >= 0 && !(heights && (s.slot >= 8 || s.slot == 4 || s.slot == 5));
	};
	size_t ground = 0;
	for (const auto& s: speakers) {
		ground += real(s) ? 1 : 0;
	}
	for (size_t i = 0; i < n; i++) {
		for (size_t j = i + 1; j < n; j++) {
			for (size_t k = j + 1; k < n; k++) {
				const Vec&   a   = speakers[i].direction;
				const Vec&   b   = speakers[j].direction;
				const Vec&   c   = speakers[k].direction;
				const double det = Dot(a, Cross(b, c));
				if (std::abs(det) < EPS) {
					continue;
				}
				// Only faces of the hull: every other speaker on the inner side of the plane.
				const Vec    ab     = {b.x - a.x, b.y - a.y, b.z - a.z};
				const Vec    ac     = {c.x - a.x, c.y - a.y, c.z - a.z};
				Vec          normal = Cross(ab, ac);
				const double side   = Dot(normal, a);
				bool         face   = std::abs(side) > EPS;
				for (size_t o = 0; face && o < n; o++) {
					face =
					    (Dot(normal, speakers[o].direction) - side) * (side > 0 ? 1.0 : -1.0) < EPS;
				}
				if (!face) {
					continue;
				}
				const double g[3] = {Dot(d, Cross(b, c)) / det, Dot(a, Cross(d, c)) / det,
				                     Dot(a, Cross(b, d)) / det};
				if (g[0] < -EPS || g[1] < -EPS || g[2] < -EPS) {
					continue;
				}
				const size_t index[3] = {i, j, k};
				const double norm     = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
				for (int v = 0; v < 3; v++) {
					const double gain = std::max(0.0, g[v]) / norm;
					const int    slot = speakers[index[v]].slot;
					if (slot >= 0) {
						out[slot] += gain;
						continue;
					}
					for (const auto& s: speakers) {
						if (real(s)) {
							out[s.slot] += gain / std::sqrt(static_cast<double>(ground));
						}
					}
				}
			}
		}
	}
	double power = 0;
	for (const double v: out) {
		power += v * v;
	}
	for (double& v: out) {
		v /= std::sqrt(power);
	}
	return out;
}

// A scene is blurred over some tens of degrees, and even a little of a sound beside the listener in
// front and back alike is lifted. So what is less than HEIGHT_FROM above the horizon is panned as
// if it were on it.
constexpr double HEIGHT_FROM = 30.0; // degrees

inline Vec Flatten(const Vec& d) {
	const double elevation = std::asin(std::clamp(d.z, -1.0, 1.0)) * 180.0 / M_PI;
	if (elevation <= 0.0) {
		return d;
	}
	return Direction(std::atan2(d.y, d.x) * 180.0 / M_PI,
	                 std::max(0.0, elevation - HEIGHT_FROM) * 90.0 / (90.0 - HEIGHT_FROM));
}

inline Table MakeTable(Layout layout, int order) {
	constexpr int DIRECTIONS = 2000;
	const auto    speakers   = Speakers(layout);
	const double  max_re     = std::cos(137.9 / (order + 1.51) * M_PI / 180.0);
	const int     channels   = (order + 1) * (order + 1);

	std::array<std::array<double, 8>, MAX_CHANNELS> t {};
	// An even spiral over the sphere and its left-right mirror image.
	for (int i = 0; i < DIRECTIONS; i++) {
		const double z = 1.0 - (2.0 * i + 1.0) / DIRECTIONS;
		const double r = std::sqrt(1.0 - z * z);
		const double a = i * M_PI * (3.0 - std::sqrt(5.0));
		for (const double mirror: {1.0, -1.0}) {
			const Vec  d {r * std::cos(a), mirror * r * std::sin(a), z};
			const auto harmonics = Harmonics(d);
			auto       gains     = Pan(speakers, layout == Layout::NeuralX ? Flatten(d) : d);
			for (int side = 0; side < 2; side++) {
				gains[side] += HEIGHT_FRONT_GAIN * gains[8 + side];
				gains[4 + side] += HEIGHT_BACK_GAIN * gains[8 + side];
			}
			for (int ch = 0; ch < channels; ch++) {
				const int    l      = static_cast<int>(std::sqrt(static_cast<double>(ch)));
				const double weight = (2 * l + 1) * Legendre(l, max_re) * harmonics[ch];
				for (int s = 0; s < 8; s++) {
					t[ch][s] += weight * gains[s];
				}
			}
		}
	}
	// A sound on the horizon gets unit power on average, as from the first-order decoder.
	double power = 0;
	for (int deg = 0; deg < 360; deg++) {
		const auto harmonics = Harmonics(Direction(deg, 0));
		for (int s = 0; s < 8; s++) {
			double v = 0;
			for (int ch = 0; ch < channels; ch++) {
				v += t[ch][s] * harmonics[ch];
			}
			power += v * v / 360.0;
		}
	}
	Table out {};
	for (int ch = 0; ch < channels; ch++) {
		for (int s = 0; s < 8; s++) {
			out[ch][s] = static_cast<float>(t[ch][s] / std::sqrt(power));
		}
	}
	return out;
}

} // namespace Libs::Audio::Ambisonics

#endif
