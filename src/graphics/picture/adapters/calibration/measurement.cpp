#include "graphics/picture/adapters/calibration/measurement.h"

#include <cstdio>
#include <string>
#include <utility>

namespace Picture::Adapters::Calibration {
namespace {
constexpr size_t   kKept         = 96; // frames
constexpr size_t   kFramesNeeded = 32;
constexpr uint64_t kFitEvery     = 15; // pictures: the fit goes over all constants of all frames
constexpr uint64_t kMostApart    = 4;  // frames between two whose constants are compared, when those between were not read
constexpr float    kStill        = 0.01f; // of a vector's unit, while the convention is not known
constexpr double   kMostMotion   = 12.0;  // elements

// A fit counts when both axes follow the picture closely, no other pair does nearly as well, and three looks in a row agree.
constexpr double kClearScore = 0.9, kAheadOfNext = 0.05;
constexpr int    kPairsNeeded = 16, kLooksNeeded = 3;

template <class T>
void KeepNewest(std::map<uint64_t, T>& frames) {
	while (frames.size() > kKept) frames.erase(frames.begin());
}
} // namespace

void Measurement::AddConstants(uint64_t frame, Size render, std::optional<Constants> constants) {
	std::lock_guard lock(mutex_);
	if (arrived_.size() >= kKept) arrived_.pop_front();
	arrived_.push_back({frame, render, std::move(constants)});
}

void Measurement::TakeArrived() {
	std::deque<Arrived> arrived;
	{
		std::lock_guard lock(mutex_);
		arrived.swap(arrived_);
	}
	for (Arrived& a: arrived) {
		if (!a.constants) {
			unread_++;
			continue;
		}
		constants_[a.frame] = std::move(*a.constants);
		render_             = a.render;
	}
	KeepNewest(constants_);
}

Measurement::Counts Measurement::Seen() const {
	return {.constants = constants_.size(), .shifts = shifts_.size()};
}

std::optional<Findings> Measurement::AddPicture(PictureSample s) {
	TakeArrived();
	pictures_++;
	if (s.input_mean > 1e-6 && s.output_mean > 0.0) {
		ratios_[s.frame] = s.output_mean / s.input_mean;
		KeepNewest(ratios_);
	} else {
		dark_++;
	}
	if (!depth_inverted_) depth_inverted_ = s.depth_inverted;
	if (IsNext(s)) {
		if (rules_.jitter_from_image && s.factor == 1) MeasureShift(s);
		motion_.Add(MotionErrors({last_input_.data(), s.input.data(), s.motion.data(), s.size, s.pitch, s.factor}, s.render));
	}
	last_input_ = std::move(s.input);
	last_frame_ = s.frame;
	return Verdict();
}

bool Measurement::IsNext(const PictureSample& s) const {
	return last_frame_ != 0 && last_frame_ + 1 == s.frame && last_input_.size() == s.input.size();
}

void Measurement::MeasureShift(const PictureSample& s) {
	const FramePair      pair {last_input_.data(), s.input.data(), s.motion.data(), s.size, s.pitch, s.factor};
	std::optional<Shift> shift;
	// A camera never quite stands still, so once the vectors can be read they are taken out.
	if (const auto motion = motion_.Verdict()) {
		shift = ShiftAfterMotion(pair, motion->ScaleX(s.render.w) / s.factor, motion->ScaleY(s.render.h) / s.factor, kMostMotion);
	} else {
		shift = ShiftWhereStill(pair, kStill);
	}
	if (!shift) return;
	shifts_[s.frame] = *shift;
	KeepNewest(shifts_);
}

std::optional<Shift> Measurement::ShiftBetween(uint64_t before, uint64_t after) const {
	Shift sum;
	for (uint64_t frame = before + 1; frame <= after; frame++) {
		const auto s = shifts_.find(frame);
		if (s == shifts_.end()) return std::nullopt;
		sum.dx += s->second.dx;
		sum.dy += s->second.dy;
		sum.n = std::max(sum.n, s->second.n);
	}
	return sum;
}

void Measurement::FitShifts() {
	std::vector<Constants> before, after;
	std::vector<Shift>     shifts;
	for (auto last = constants_.begin(), it = last; it != constants_.end(); last = it++) {
		if (it == last || it->first - last->first > kMostApart) continue;
		if (const auto shift = ShiftBetween(last->first, it->first)) {
			before.push_back(last->second);
			after.push_back(it->second);
			shifts.push_back(*shift);
		}
	}
	fits_ = FitJitter(before, after, shifts, render_);
	if (pictures_ % 60 == 0) LogFits(shifts.size());
}

void Measurement::LogFits(size_t usable) const {
	std::string list;
	for (const auto& f: fits_) {
		char b[320];
		std::snprintf(b, sizeof(b), "%s{\"block\":%u,\"dword\":[%u,%u],\"k\":[%.4g,%.4g],\"fit\":[%.4g,%.4g],\"r\":[%.4f,%.4f],\"max\":[%.3g,%.3g],\"pairs\":%d}",
		              list.empty() ? "" : ",", f.block, f.x, f.y, f.kx, f.ky, f.fit_kx, f.fit_ky, f.rx, f.ry, f.max_x, f.max_y, f.pairs);
		list += b;
	}
	LogJson("{\"event\":\"taa_calibration\",\"how\":\"jitter_from_image\",\"static_pairs\":%zu,\"usable\":%zu,\"candidates\":[%s]}", shifts_.size(), usable,
	        list.c_str());
}

std::optional<JitterFit> Measurement::ClearFit() const {
	if (fits_.empty() || !(fits_[0].Score() >= kClearScore) || fits_[0].pairs < kPairsNeeded) return std::nullopt;
	if (fits_.size() >= 2 && !(fits_[1].Score() < fits_[0].Score() - kAheadOfNext)) return std::nullopt;
	return fits_[0];
}

std::optional<JitterFit> Measurement::JitterByPicture() {
	if (!rules_.jitter_from_image || pictures_ % kFitEvery != 0) return std::nullopt;
	FitShifts();
	const auto fit  = ClearFit();
	const bool same = fit && steady_ && fit->block == steady_->block && fit->x == steady_->x && fit->y == steady_->y;
	steady_looks_   = same ? steady_looks_ + 1 : fit ? 1 : 0;
	steady_         = fit;
	return steady_looks_ >= kLooksNeeded ? fit : std::nullopt;
}

std::optional<Findings> Measurement::Verdict() {
	std::vector<Constants> frames;
	std::vector<double>    ratios;
	for (const auto& [frame, constants]: constants_) {
		if (const auto it = ratios_.find(frame); it != ratios_.end()) {
			frames.push_back(constants);
			ratios.push_back(it->second);
		}
	}
	const auto by_constants = FindJitter(frames, render_);
	const auto by_picture   = JitterByPicture();
	const auto exposure     = FindExposure(ratios, frames);
	const auto motion       = motion_.Verdict();
	if (pictures_ % 120 == 0) {
		LogJson("{\"event\":\"taa_calibration\",\"how\":\"progress\",\"frames\":%zu,\"snapshots\":%zu,\"ratios\":%zu,\"snapshot_failures\":%llu,"
		        "\"ratio_rejects\":%llu,\"jitter\":%d,\"exposure\":%d,\"vector_pairs\":%d,\"decisive\":%d,\"depth\":%d}",
		        frames.size(), constants_.size(), ratios_.size(), static_cast<unsigned long long>(unread_), static_cast<unsigned long long>(dark_),
		        by_constants ? 1 : 0, exposure ? 1 : 0, motion_.Pairs(), motion_.Votes(), depth_inverted_ ? 1 : 0);
	}
	const bool jitter = rules_.jitter_from_image ? by_picture.has_value() : by_constants.has_value();
	if (frames.size() < kFramesNeeded || !jitter || !exposure || !motion || !depth_inverted_) return std::nullopt;

	Findings out;
	if (by_picture) {
		out.jitter       = rules_.blocks[by_picture->block];
		out.jitter_x     = by_picture->x;
		out.jitter_y     = by_picture->y;
		out.jitter_units = Units::Pixels;
		out.jitter_kx    = by_picture->kx;
		out.jitter_ky    = by_picture->ky;
	} else {
		out.jitter       = rules_.blocks[by_constants->block];
		out.jitter_x     = by_constants->dword;
		out.jitter_y     = by_constants->dword + 1u;
		out.jitter_units = by_constants->units;
	}
	if (!exposure->none) out.exposure = {.block = rules_.blocks[exposure->block], .dword = exposure->dword};
	out.motion         = *motion;
	out.depth_inverted = *depth_inverted_;
	return out;
}

} // namespace Picture::Adapters::Calibration
