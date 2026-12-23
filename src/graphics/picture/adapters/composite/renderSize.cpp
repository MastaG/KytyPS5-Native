#include "graphics/picture/adapters/composite/renderSize.h"

namespace Picture::Adapters::Composite {

std::optional<int> RenderSizeFollower::AmongWritten(int seen, int current, std::pair<int, int> written) {
	const bool one_of_them = seen == written.first || seen == written.second;
	return one_of_them && seen != current ? std::optional(seen) : std::nullopt;
}

std::optional<int> RenderSizeFollower::Live(int seen, int current, int highest, bool whole) {
	if (seen <= 0 || seen < highest || seen == current || !whole) {
		candidate_ = -1;
		seen_      = 0;
		return std::nullopt;
	}
	seen_      = seen == candidate_ ? seen_ + 1u : 1u;
	candidate_ = seen;
	if (seen_ < kFramesToFollow) return std::nullopt;
	candidate_ = -1;
	seen_      = 0;
	return seen;
}

void RenderSizeFollower::Refused(Size render) {
	if (++refused_ >= kFramesToSay) told_.store((render.w << 16u) | (render.h & 0xffffu));
}
void RenderSizeFollower::EndRefusals() {
	refused_ = 0;
	ForgetRefused();
}
Size RenderSizeFollower::RefusedSize() const {
	const uint32_t v = told_.load();
	return {v >> 16u, v & 0xffffu};
}

} // namespace Picture::Adapters::Composite
