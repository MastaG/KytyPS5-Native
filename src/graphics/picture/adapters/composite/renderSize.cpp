#include "graphics/picture/adapters/composite/renderSize.h"

#include <algorithm>

namespace Picture::Adapters::Composite {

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
	uint64_t row = row_.load(), longer = 0;
	do { // (another thread may end the row meanwhile)
		longer = (std::min<uint64_t>((row >> 32u) + 1u, kFramesToSay) << 32u) | (render.w << 16u) | (render.h & 0xffffu);
	} while (!row_.compare_exchange_weak(row, longer));
}
Size RenderSizeFollower::RefusedSize() const {
	const uint64_t row = row_.load();
	if (row >> 32u < kFramesToSay) return {};
	return {static_cast<uint32_t>(row >> 16u) & 0xffffu, static_cast<uint32_t>(row) & 0xffffu};
}

} // namespace Picture::Adapters::Composite
