#include "graphics/picture/framegen/shownCounts.h"

#include <cinttypes>
#include <cstdio>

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
	if (dynamic.vblanks != 0) text += DynamicLine();
	dynamic    = {};
	generated_ = real_ = 0;
	since_             = now;
	return text;
}

} // namespace Picture::FrameGen
