#include "graphics/picture/framegen/shownCounts.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <numeric>

namespace Picture::FrameGen {

std::string ShownCounts::DynamicLine() const {
	const DynamicCounts& d = dynamic;
	char                 line[512];
	std::snprintf(line, sizeof(line),
	              "[frame generation] dynamic: %" PRIu64 " ticks, %" PRIu64 " between frames (%" PRIu64 " wanted), gaps 1:%" PRIu64 " 2:%" PRIu64
	              " 3:%" PRIu64 " 4+:%" PRIu64 "; %" PRIu64 " advances (%" PRIu64 " resets, %" PRIu64 " failed), %" PRIu64
	              " without guides, %" PRIu64 " priming; %" PRIu64 " frames, %" PRIu64 " untagged\n",
	              d.vblanks, d.between, d.wanted, d.apart[1], d.apart[2], d.apart[3], d.apart[4], d.pairs, d.started_over, d.refused, d.no_guides,
	              d.not_shown, d.frames, d.unknown);
	return line;
}

void ShownCounts::At(double time) {
	const double interval = time - last_;
	if (last_ != 0 && interval >= 0 && interval < 0.25 && intervals_.size() < kIntervals) intervals_.push_back(interval);
	last_ = time;
}

std::string ShownCounts::EvenLine() {
	std::string text;
	char        part[256];
	if (pace.on_time + pace.early + pace.late != 0) {
		std::snprintf(part, sizeof(part),
		              ", real frames: %" PRIu64 " at their time, %" PRIu64 " early (the next flip came first), %" PRIu64
		              " late (over %.0f ms); a generated one done %.1f ms after its flip, lead %.2f ms",
		              pace.on_time, pace.early, pace.late, PaceCounts::kLate * 1e3, pace.latency * 1e3, pace.lead * 1e3);
		text = part;
	}
	if (!intervals_.empty()) {
		std::sort(intervals_.begin(), intervals_.end());
		const size_t n    = intervals_.size();
		const double mean = std::accumulate(intervals_.begin(), intervals_.end(), 0.0) / static_cast<double>(n);
		std::snprintf(part, sizeof(part), "%.1f ms between pictures (90 %% within %.1f-%.1f)", mean * 1e3, intervals_[n / 20] * 1e3,
		              intervals_[n - 1 - n / 20] * 1e3);
		text = part + text;
	} else if (!text.empty()) {
		text = text.substr(2);
	}
	intervals_.clear();
	return text.empty() ? text : "[frame generation] pacing: " + text + "\n";
}

std::string ShownCounts::Shown(bool generated, double now) {
	if (!started_) {
		started_ = true;
		since_   = now;
	}
	(generated ? generated_ : real_)++;
	const double s = now - since_;
	if (s < 5.0) return {};
	char line[256];
	std::snprintf(line, sizeof(line), "[frame generation] %.1f s: %" PRIu64 " generated + %" PRIu64 " real presents (%.1f + %.1f per second)\n", s,
	              generated_, real_, static_cast<double>(generated_) / s, static_cast<double>(real_) / s);
	std::string text = line;
	text += EvenLine();
	if (dynamic.vblanks != 0) text += DynamicLine();
	dynamic    = {};
	pace       = {};
	generated_ = real_ = 0;
	since_             = now;
	return text;
}

} // namespace Picture::FrameGen
