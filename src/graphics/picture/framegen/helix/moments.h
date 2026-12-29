// The moments between two real frames at which HelixSR's library makes pictures: it is asked for one of `count` pictures at even steps. No Vulkan.
#pragma once
#include <cstdint>

namespace Picture::FrameGen::Helix {

constexpr uint32_t kMostPictures = 5; // between two real frames

struct Moment {
	uint32_t count = 0, index = 0; // the `index`th of `count`, from 1. No count: none
	[[nodiscard]] constexpr float At() const { return static_cast<float>(index) / static_cast<float>(count + 1); }
	bool operator==(const Moment&) const = default;
};
constexpr Moment kHalfway {1, 1};

// The one nearest to `t`, 0 the first frame and 1 the second. None: one of the frames is nearer. Of the same moment the one with fewer pictures, so that a first one
// (which costs one picture instead of two, wire.h) is taken where there is one.
constexpr Moment MomentNear(float t) {
	const auto away = [t](float at) { return at > t ? at - t : t - at; };
	Moment     best {};
	float      least = away(0) < away(1) ? away(0) : away(1);
	for (uint32_t count = 1; count <= kMostPictures; count++) {
		for (uint32_t index = 1; index <= count; index++) {
			const Moment m {count, index};
			if (away(m.At()) < least - 1e-4f) best = m, least = away(m.At());
		}
	}
	return best;
}

} // namespace Picture::FrameGen::Helix
