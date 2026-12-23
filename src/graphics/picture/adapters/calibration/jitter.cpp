#include "graphics/picture/adapters/calibration/jitter.h"

#include <map>
#include <utility>

namespace Picture::Adapters::Calibration {
namespace {
constexpr size_t kFramesToFind = 16, kPairsToFit = 12, kFitsKept = 5;

// The values of two neighbouring constants over all frames.
struct Series {
	double max_x = 0, max_y = 0, sum_x = 0, sum_y = 0;
	int    changes = 0;
	size_t distinct = 0;
};
std::optional<Series> SeriesOf(const std::vector<Constants>& frames, size_t block, size_t dword) {
	Series                                 s;
	std::map<std::pair<float, float>, int> seen;
	const std::vector<float>*              before = nullptr;
	for (const Constants& frame: frames) {
		if (frame.size() != frames[0].size() || frame[block].size() != frames[0][block].size()) return std::nullopt;
		const float x = frame[block][dword], y = frame[block][dword + 1];
		if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
		s.max_x = std::max(s.max_x, std::fabs(static_cast<double>(x)));
		s.max_y = std::max(s.max_y, std::fabs(static_cast<double>(y)));
		s.sum_x += x;
		s.sum_y += y;
		seen[{x, y}]++;
		if (before != nullptr && (x != (*before)[dword] || y != (*before)[dword + 1])) s.changes++;
		before = &frame[block];
	}
	s.distinct = seen.size();
	return s;
}
// A jitter reaches half a pixel to each side: that is 0.5 in pixels, 0.5 / size in UV, 1 / size in clip space. With some room.
std::optional<Units> UnitsOf(const Series& s, Size render) {
	const auto between = [](double x, double y, double least, double most) { return x <= most && y <= most && x >= least && y >= least; };
	const double x = s.max_x * render.w, y = s.max_y * render.h;
	if (between(s.max_x, s.max_y, 0.1, 0.55)) return Units::Pixels;
	if (between(x, y, 0.1, 0.6)) return Units::Uv;
	if (between(x, y, 0.2, 1.2)) return Units::Ndc;
	return std::nullopt;
}

// What a pair of constants did in the frame pairs, next to the displacement of the picture.
struct Correlation {
	double sxx = 0, sdx = 0, sdd = 0, syy = 0, sdy = 0, see = 0; // sums of products: constant x, displacement x, the same for y
	double mx = 0, mx2 = 0, my = 0, my2 = 0;                     // the values themselves
	double max_x = 0, max_y = 0;
	int    used = 0, moved = 0;

	[[nodiscard]] bool Enough() const {
		return used >= static_cast<int>(kPairsToFit) && moved >= used * 3 / 4 && sxx > 0 && syy > 0 && sdd > 0 && see > 0;
	}
	// A jitter's mean lies well within its spread; the filter weights a game makes from it are all positive.
	[[nodiscard]] bool Centred() const {
		const double n  = static_cast<double>(used);
		const double ax = mx / n, ay = my / n, vx = mx2 / n - ax * ax, vy = my2 / n - ay * ay;
		return vx > 0 && vy > 0 && !(std::fabs(ax) > 0.6 * std::sqrt(vx)) && !(std::fabs(ay) > 0.6 * std::sqrt(vy));
	}
};
std::optional<Correlation> Correlate(const std::vector<Constants>& before, const std::vector<Constants>& after, const std::vector<Shift>& shifts,
                                     size_t block, size_t i, size_t j) {
	Correlation c;
	for (size_t k = 0; k < shifts.size(); k++) {
		const double x = after[k][block][i], y = after[k][block][j];
		const double dx = x - before[k][block][i], dy = y - before[k][block][j];
		if (std::isnan(dx) || std::isnan(dy)) continue; // (the block of one of the frames was not read)
		if (!std::isfinite(dx) || !std::isfinite(dy) || !(std::fabs(dx) < 1e3) || !(std::fabs(dy) < 1e3)) return std::nullopt;
		c.used++;
		if (dx != 0.0 && dy != 0.0) c.moved++;
		c.mx += x;
		c.mx2 += x * x;
		c.my += y;
		c.my2 += y * y;
		c.max_x = std::max(c.max_x, std::fabs(x));
		c.max_y = std::max(c.max_y, std::fabs(y));
		c.sxx += dx * dx;
		c.sdx += shifts[k].dx * dx;
		c.sdd += shifts[k].dx * shifts[k].dx;
		c.syy += dy * dy;
		c.sdy += shifts[k].dy * dy;
		c.see += shifts[k].dy * shifts[k].dy;
	}
	return c;
}
bool BlockIsWhole(const std::vector<Constants>& before, const std::vector<Constants>& after, size_t block) { // in every frame, of one size
	const size_t blocks = after[0].size(), n = after[0][block].size();
	for (size_t k = 0; k < after.size(); k++) {
		if (after[k].size() != blocks || before[k].size() != blocks || after[k][block].size() != n || before[k][block].size() != n) return false;
	}
	return true;
}

// The slope says the sign. Its size reads short on fine detail (0.11 to 0.49 of the true one were seen at correlations above 0.93), so the unit
// is told by the values themselves: the one in which the largest is nearest to half a pixel.
void SetToUnit(JitterFit* f, Size render) {
	const double units_x[] = {1.0, static_cast<double>(render.w), 0.5 * render.w}; // pixels, UV, clip space
	const double units_y[] = {1.0, static_cast<double>(render.h), 0.5 * render.h};
	const auto   between   = [](double v, double least, double most) { return v > least && v < most; };
	int          best      = -1;
	double       least     = 1e9;
	for (int u = 0; u < 3; u++) {
		const double px = f->max_x * units_x[u], py = f->max_y * units_y[u];
		const double off = std::fabs(std::log(px / 0.5)) + std::fabs(std::log(py / 0.5));
		const double sx = std::fabs(f->kx) / units_x[u], sy = std::fabs(f->ky) / units_y[u];
		if (between(px, 0.25, 0.8) && between(py, 0.25, 0.8) && between(sx, 0.05, 1.6) && between(sy, 0.05, 1.6) && off < least) {
			least = off;
			best  = u;
		}
	}
	f->fit_kx = f->kx;
	f->fit_ky = f->ky;
	if (best >= 0) {
		f->kx = f->kx < 0 ? -units_x[best] : units_x[best];
		f->ky = f->ky < 0 ? -units_y[best] : units_y[best];
	} else {
		f->rx = f->ry = 0; // a jitter in no unit is none
	}
}
void SortByScore(std::vector<JitterFit>& fits) {
	std::sort(fits.begin(), fits.end(), [](const JitterFit& a, const JitterFit& b) { return a.Score() > b.Score(); });
}
// A game may keep the same constants twice: the copy is no rival.
std::vector<JitterFit> WithoutCopies(const std::vector<JitterFit>& fits) {
	std::vector<JitterFit> out;
	for (const auto& f: fits) {
		const auto same = [&f](const JitterFit& u) { return u.rx == f.rx && u.ry == f.ry && u.kx == f.kx && u.ky == f.ky; };
		if (std::none_of(out.begin(), out.end(), same)) out.push_back(f);
	}
	return out;
}
} // namespace

std::optional<JitterFound> FindJitter(const std::vector<Constants>& frames, Size render) {
	if (frames.size() < kFramesToFind || render.w == 0 || render.h == 0) return std::nullopt;
	std::optional<JitterFound> best;
	double                     best_score = 0;
	const double               n = static_cast<double>(frames.size());
	for (size_t b = 0; b < frames[0].size(); b++) {
		for (size_t i = 0; i + 1 < frames[0][b].size(); i++) {
			const auto s = SeriesOf(frames, b, i);
			if (!s || s->max_x == 0 || s->max_y == 0) continue;
			// Another value nearly every frame, and one that was there before: a sequence, not noise and not a counter.
			const double change_rate = static_cast<double>(s->changes) / (n - 1);
			if (change_rate < 0.8 || s->distinct < 4 || s->distinct > frames.size() * 3 / 4 + 1) continue;
			const auto units = UnitsOf(*s, render);
			if (!units) continue;
			const double mean_x = std::fabs(s->sum_x / n), mean_y = std::fabs(s->sum_y / n), m = std::max(s->max_x, s->max_y);
			if (mean_x > 0.35 * m || mean_y > 0.35 * m) continue;
			const double score = change_rate + 1.0 / (1.0 + mean_x / m + mean_y / m);
			if (!best || score > best_score) {
				best       = JitterFound {static_cast<uint32_t>(b), static_cast<uint32_t>(i), *units};
				best_score = score;
			}
		}
	}
	return best;
}

std::vector<JitterFit> FitJitter(const std::vector<Constants>& before, const std::vector<Constants>& after, const std::vector<Shift>& shifts, Size render) {
	std::vector<JitterFit> fits;
	if (after.size() != shifts.size() || before.size() != shifts.size() || shifts.size() < kPairsToFit) return fits;
	for (size_t b = 0; b < after[0].size(); b++) {
		if (!BlockIsWhole(before, after, b)) continue;
		const size_t n = after[0][b].size();
		for (size_t i = 0; i < n; i++) {
			for (const size_t j: {i + 1, i + 4}) { // neighbours, or one below the other in a matrix
				if (j >= n) continue;
				const auto c = Correlate(before, after, shifts, b, i, j);
				if (!c || !c->Enough() || !c->Centred()) continue;
				JitterFit f;
				f.block = static_cast<uint32_t>(b);
				f.x     = static_cast<uint32_t>(i);
				f.y     = static_cast<uint32_t>(j);
				f.kx    = c->sdx / c->sxx;
				f.ky    = c->sdy / c->syy;
				f.rx    = c->sdx / std::sqrt(c->sxx * c->sdd);
				f.ry    = c->sdy / std::sqrt(c->syy * c->see);
				f.pairs = c->used;
				f.max_x = c->max_x;
				f.max_y = c->max_y;
				if (!(f.Score() < 0.5)) fits.push_back(f);
			}
		}
	}
	SortByScore(fits);
	fits = WithoutCopies(fits);
	if (fits.size() > kFitsKept) fits.resize(kFitsKept);
	for (JitterFit& f: fits) SetToUnit(&f, render);
	SortByScore(fits);
	return fits;
}

} // namespace Picture::Adapters::Calibration
