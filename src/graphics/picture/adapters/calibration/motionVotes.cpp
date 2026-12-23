#include "graphics/picture/adapters/calibration/motionVotes.h"

#include <algorithm>
#include <cmath>

namespace Picture::Adapters::Calibration {
namespace {
constexpr int    kLeastMoving = 2000; // pixels
constexpr double kAheadOfNone = 0.85, kAheadOfSecond = 0.92;
constexpr int    kVotesNeeded = 4;

struct Plane { // brightness; past the edge the edge goes on
	const float* at;
	Size         size;
	uint32_t     pitch;
	float        operator()(int x, int y) const {
		x = std::clamp(x, 0, static_cast<int>(size.w) - 1);
		y = std::clamp(y, 0, static_cast<int>(size.h) - 1);
		return at[static_cast<size_t>(y) * pitch + static_cast<size_t>(x)];
	}
};
} // namespace

const std::vector<Convention>& Conventions() {
	static const std::vector<Convention> all = [] {
		std::vector<Convention> out;
		for (const Units units: {Units::Uv, Units::Ndc, Units::Pixels}) {
			for (const int sx: {-1, 1}) {
				for (const int sy: {-1, 1}) out.push_back({sx, sy, units});
			}
		}
		return out;
	}();
	return all;
}

std::vector<double> MotionErrors(const FramePair& p, Size render) {
	const auto&         conventions = Conventions();
	const size_t        none        = conventions.size();
	const Plane         before {p.before, p.size, p.pitch}, after {p.after, p.size, p.pitch};
	std::vector<double> error(none + 1, 0.0), dx(none), dy(none);
	int                 moving = 0;
	for (uint32_t uy = 2; uy + 2 < p.size.h; uy += 2) {
		for (uint32_t ux = 2; ux + 2 < p.size.w; ux += 2) {
			const int    x = static_cast<int>(ux), y = static_cast<int>(uy);
			const float* v = p.motion + (static_cast<size_t>(uy) * p.pitch + ux) * 2;
			if (!std::isfinite(v[0]) || !std::isfinite(v[1])) continue;
			const float here   = after(x, y);
			const float detail = std::fabs(after(x + 1, y) - after(x - 1, y)) + std::fabs(after(x, y + 1) - after(x, y - 1));
			if (!(detail > 0.01f * (here + 0.01f))) continue; // any motion fits a flat patch
			// One that at least one convention moves by an element. All are judged by the same pixels: a wrong scale lands far away.
			bool moves = false;
			for (size_t k = 0; k < none; k++) {
				dx[k] = conventions[k].sx * v[0] * conventions[k].UnitX(render.w) / p.factor;
				dy[k] = conventions[k].sy * v[1] * conventions[k].UnitY(render.h) / p.factor;
				moves = moves || std::hypot(dx[k], dy[k]) >= 1.0;
			}
			if (!moves) continue;
			moving++;
			const auto off = [here](float was) { return std::fabs(was - here) / (here + 0.05f); };
			for (size_t k = 0; k < none; k++) {
				error[k] += off(before(static_cast<int>(std::lround(ux + dx[k])), static_cast<int>(std::lround(uy + dy[k]))));
			}
			error[none] += off(before(x, y));
		}
	}
	if (moving < kLeastMoving) return {};
	for (double& e: error) e /= moving;
	return error;
}

MotionVotes::MotionVotes(): wins_(Conventions().size(), 0) {}

void MotionVotes::Add(const std::vector<double>& errors) {
	if (errors.empty()) return;
	pairs_++;
	const size_t none = Conventions().size();
	const auto   best = std::min_element(errors.begin(), errors.begin() + static_cast<ptrdiff_t>(none)) - errors.begin();
	double       second = 1e9;
	for (size_t k = 0; k < none; k++) {
		if (k != static_cast<size_t>(best)) second = std::min(second, errors[k]);
	}
	if (errors[static_cast<size_t>(best)] < kAheadOfNone * errors[none] && errors[static_cast<size_t>(best)] < kAheadOfSecond * second) {
		wins_[static_cast<size_t>(best)]++;
		votes_++;
	}
}

std::optional<Convention> MotionVotes::Verdict() const {
	if (votes_ < kVotesNeeded) return std::nullopt;
	const auto best = std::max_element(wins_.begin(), wins_.end()) - wins_.begin();
	if (wins_[static_cast<size_t>(best)] * 4 < votes_ * 3) return std::nullopt;
	return Conventions()[static_cast<size_t>(best)];
}

} // namespace Picture::Adapters::Calibration
