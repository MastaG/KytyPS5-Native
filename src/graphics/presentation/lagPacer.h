#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace Libs::VideoOut {

class LagPacer {
public:
	struct Report {
		uint64_t frames = 0, slept = 0, late = 0;
		double   sleep = 0, slack = 0, need = 0;
		bool     no_effect = false, settled = false;
	};

	void SetMargin(double seconds) { margin_ = seconds; }

	void Reserved() {
		reserved_ = true;
		if (flying_.size() >= kMost) flying_.pop_front();
		flying_.push_back(next_);
		next_ = {};
	}

	void Shown(double ready, double at, double interval) {
		if (interval <= 0 || ready <= 0) return;
		if (interval != interval_ || at - last_shown_ > kBreak) Settle();
		if (interval == interval_ && last_shown_ > 0) {
			const double slack = last_shown_ + interval - ready;
			if (slack < 0) report_.late++;
			report_.slack += std::max(slack, -interval);
			report_.frames++;
		}
		interval_   = interval;
		last_shown_ = at;
		if (flying_.empty()) return;
		const Frame frame = flying_.front();
		flying_.pop_front();
		if (frame.epoch != epoch_ || frame.start <= 0) return;
		took_[count_ % kWindow] = ready - frame.start;
		count_++;
		const double lately = Lately();
		if (settled_ && lately > need_ + kGain) {
			need_   = lately;
			forget_ = count_ - kRecent;
		}
		if (!settled_ && count_ >= kFirst) Conclude();
	}

	double Start(double now) {
		if (!reserved_) return 0;
		reserved_ = false;
		double wait = 0;
		if (need_known_ && now - last_shown_ < 4 * interval_) {
			if (settled_ && count_ >= kFirst) {
				const double need = Needed();
				usual_ = need > usual_ ? std::min(need, usual_ + kEase) : usual_ - kSlow;
				need_  = std::max(std::max(need, usual_ - kFar), need_ - kEase);
			}
			const double shown = std::max(last_shown_ + interval_, now) + static_cast<double>(flying_.size()) * interval_;
			wait               = std::clamp(shown - need_ - margin_ - now, 0.0, interval_);
			pinned_            = wait >= 0.97 * interval_ ? pinned_ + 1 : 0;
			if (pinned_ >= kPinned) no_effect_ = true;
		}
		next_ = {now + wait, epoch_};
		if (wait > 0) {
			report_.slept++;
			report_.sleep += wait;
		}
		return wait;
	}

	bool NoEffect() const { return no_effect_; }

	Report Take() {
		Report r    = report_;
		r.need      = need_;
		r.no_effect = no_effect_;
		r.settled   = settled_;
		report_     = {};
		return r;
	}

private:
	struct Frame {
		double   start = 0;
		uint32_t epoch = 0;
	};

	static constexpr size_t kWindow = 100;
	static constexpr size_t kFirst  = 10;
	static constexpr size_t kMost   = 24;
	static constexpr int    kPinned = 60;
	static constexpr double kBreak  = 2.0;
	static constexpr double kEase   = 0.0005;
	static constexpr double kSpike  = 0.012;
	static constexpr double kGain   = 0.004;
	static constexpr double kFar    = 0.015;
	static constexpr double kUnknown = 0.1;
	static constexpr double kSlow   = 0.00002;
	static constexpr size_t kRecent = 3;

	void Settle() {
		settled_    = false;
		need_known_ = false;
		count_      = 0;
		forget_     = 0;
		pinned_     = 0;
		epoch_++;
	}

	double Lately() const {
		if (count_ < kRecent) return -1e9;
		double least = took_[(count_ - 1) % kWindow];
		for (size_t i = 1; i < kRecent; i++) least = std::min(least, took_[(count_ - 1 - i) % kWindow]);
		return least;
	}

	double Needed() const {
		const size_t n = std::min(count_ - forget_, kWindow);
		std::array<double, kWindow> sorted;
		for (size_t i = 0; i < n; i++) sorted[i] = took_[(count_ - 1 - i) % kWindow];
		std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(n));
		const double high = sorted[n >= 50 ? n - 2 : n - 1];
		return std::min(high, sorted[n / 2] + kSpike);
	}

	void Conclude() {
		const double need = Needed();
		if (need_known_ && need > need_ - kGain) {
			settled_ = true;
			need_    = std::max(need, need_);
			usual_   = need_ - kUnknown;
			return;
		}
		need_       = need;
		need_known_ = true;
		count_      = 0;
		forget_     = 0;
		epoch_++;
	}

	std::array<double, kWindow> took_ {};
	std::deque<Frame>           flying_;
	Frame                       next_;
	size_t                      count_ = 0, forget_ = 0;
	uint32_t                    epoch_ = 0;
	int                         pinned_ = 0;
	double                      margin_ = 0.005, interval_ = 0, last_shown_ = 0, need_ = 0, usual_ = 0;
	bool                        reserved_ = false, settled_ = false, need_known_ = false, no_effect_ = false;
	Report                      report_;
};

} // namespace Libs::VideoOut
