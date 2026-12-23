#include "graphics/picture/adapters/calibration/imageShift.h"

#include <cmath>
#include <cstddef>
#include <initializer_list>

namespace Picture::Adapters::Calibration {
namespace {
constexpr uint32_t kLeastPixels = 4000;
constexpr double   kMostShift   = 1.5; // elements: above that it is no jitter
constexpr float    kMostBright  = 65504.0f; // the largest half

bool Usable(float v) {
	return std::isfinite(v) && v >= 0.0f && v < kMostBright;
}
bool AllUsable(std::initializer_list<float> values) {
	for (const float v: values) {
		if (!Usable(v)) return false;
	}
	return true;
}
// Brightness with the highlights pressed together, so that they do not decide alone.
template <class T>
T Pressed(T v) {
	return v / (v + static_cast<T>(0.18));
}

double Det3(const double a[3][3]) {
	return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
	       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}

// Least squares over pixels: change = -(gradient_x * dx + gradient_y * dy) + e, with e a change of brightness of the whole picture.
class Fit {
public:
	void Add(double gx, double gy, double change) {
		if (gx * gx + gy * gy < 1e-6 || std::fabs(change) > 0.15) return; // flat, or something else happened there
		const double r[3] = {-gx, -gy, 1.0};
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) m_[a][b] += r[a] * r[b];
			v_[a] += r[a] * change;
		}
		n_++;
	}
	[[nodiscard]] std::optional<Shift> Solve(uint32_t factor) const {
		if (n_ < kLeastPixels) return std::nullopt;
		const double d       = Det3(m_);
		const double texture = m_[0][0] * m_[1][1] - m_[0][1] * m_[0][1]; // near 0: detail in one direction only
		if (!(std::fabs(d) > 1e-12) || texture < 0.05 * m_[0][0] * m_[1][1]) return std::nullopt;
		double shift[2];
		for (int c = 0; c < 2; c++) { // Cramer's rule
			double a[3][3];
			for (int r = 0; r < 3; r++) {
				for (int k = 0; k < 3; k++) a[r][k] = k == c ? v_[r] : m_[r][k];
			}
			shift[c] = Det3(a) / d;
			if (!std::isfinite(shift[c]) || std::fabs(shift[c]) > kMostShift) return std::nullopt;
		}
		return Shift {shift[0] * factor, shift[1] * factor, n_};
	}

private:
	double   m_[3][3] {}, v_[3] {};
	uint32_t n_ = 0;
};
} // namespace

std::optional<Shift> ShiftWhereStill(const FramePair& p, float still) {
	Fit          fit;
	const size_t row      = p.pitch;
	const auto   is_still = [&p, still](size_t i) { // (NaN is not)
		return std::fabs(p.motion[i * 2]) <= still && std::fabs(p.motion[i * 2 + 1]) <= still;
	};
	const auto pressed = [](float v) { return Pressed(v); };
	for (uint32_t y = 2; y + 2 < p.size.h; y++) {
		for (uint32_t x = 2; x + 2 < p.size.w; x++) {
			const size_t i = y * row + x;
			if (!(is_still(i) && is_still(i - 1) && is_still(i + 1) && is_still(i - row) && is_still(i + row))) continue;
			const float *b = p.before + i, *a = p.after + i;
			const auto   r = static_cast<ptrdiff_t>(row);
			if (!AllUsable({b[-1], b[1], b[-r], b[r], b[0], a[0], a[-1], a[1], a[-r], a[r]})) continue;
			const double gx = 0.25 * (pressed(b[1]) - pressed(b[-1]) + pressed(a[1]) - pressed(a[-1]));
			const double gy = 0.25 * (pressed(b[r]) - pressed(b[-r]) + pressed(a[r]) - pressed(a[-r]));
			fit.Add(gx, gy, pressed(a[0]) - pressed(b[0]));
		}
	}
	return fit.Solve(p.factor);
}

std::optional<Shift> ShiftAfterMotion(const FramePair& p, double kx, double ky, double most) {
	Fit          fit;
	const size_t row     = p.pitch;
	const auto   pressed = [](double v) { return Pressed(v); };
	for (uint32_t y = 3; y + 3 < p.size.h; y++) {
		for (uint32_t x = 3; x + 3 < p.size.w; x++) {
			const size_t i  = y * row + x;
			const double mx = kx * p.motion[i * 2], my = ky * p.motion[i * 2 + 1];
			if (!(std::fabs(mx) <= most && std::fabs(my) <= most)) continue;
			const auto alike = [&](size_t k) {
				return std::fabs(kx * p.motion[k * 2] - mx) < 0.05 && std::fabs(ky * p.motion[k * 2 + 1] - my) < 0.05;
			};
			if (!(alike(i - 1) && alike(i + 1) && alike(i - row) && alike(i + row))) continue;
			const double px = x + mx, py = y + my;
			if (px < 2 || py < 2 || px > p.size.w - 3 || py > p.size.h - 3) continue;
			const int    x0 = static_cast<int>(std::floor(px)), y0 = static_cast<int>(std::floor(py));
			const double fx = px - x0, fy = py - y0;
			const float *b = p.before + static_cast<size_t>(y0) * row + x0, *a = p.after + i;
			const auto   r = static_cast<ptrdiff_t>(row);
			if (!AllUsable({b[0], b[1], b[r], b[r + 1], a[0], a[-1], a[1], a[-r], a[r]})) continue;
			const double was = (pressed(b[0]) * (1 - fx) + pressed(b[1]) * fx) * (1 - fy) + (pressed(b[r]) * (1 - fx) + pressed(b[r + 1]) * fx) * fy;
			const double gx = 0.5 * (pressed(a[1]) - pressed(a[-1])), gy = 0.5 * (pressed(a[r]) - pressed(a[-r]));
			fit.Add(gx, gy, pressed(a[0]) - was);
		}
	}
	return fit.Solve(p.factor);
}

} // namespace Picture::Adapters::Calibration
