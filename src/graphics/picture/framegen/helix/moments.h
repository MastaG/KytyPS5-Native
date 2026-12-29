// The pictures HelixSR's library makes between two real frames, and the order it has to be asked for them in. No Vulkan.
//
// It makes sets: `count` pictures at even steps, of which it is asked for one at a time. How it takes the frames in was found by asking (bench, 2026-12-29, 34 pictures of
// 14 orders beside those of the usual order, all of them explained by this):
//   - a set's first picture (index 1) opens a pair: with it the library looks at the new frame;
//   - its last one (index == count) closes the pair: with it the library keeps the frame for the next pair;
//   - between the two any picture of any set can be had, the same to the bit as in the usual order. The last one can be of another set than the first;
//   - after the last one a picture shows the newer frame, and a pair that was not opened and closed spoils the next one.
// The picture halfway (1 of 1) is both.
#pragma once
#include <cstdint>

namespace Picture::FrameGen::Helix {

constexpr uint32_t kMostPictures = 5; // in a set

struct Moment {
	uint32_t count = 0, index = 0; // the `index`th of `count`, from 1. No count: none
	[[nodiscard]] constexpr float At() const { return static_cast<float>(index) / static_cast<float>(count + 1); }
	bool operator==(const Moment&) const = default;
};
constexpr Moment kHalfway {1, 1};

// The one nearest to `t`, 0 the first frame and 1 the second. None: one of the frames is nearer. Of the same moment the one of the smallest set. `set`: a set of so
// many was asked for already, so it is not a first one, and one of that set goes before (the last of another set would close the pair in front of the rest of this one).
constexpr Moment MomentNear(float t, uint32_t set = 0) {
	const auto away = [t](float at) { return at > t ? at - t : t - at; };
	Moment     best {};
	float      least = away(0) < away(1) ? away(0) : away(1);
	for (uint32_t i = set != 0 ? 0 : 1; i <= kMostPictures; i++) {
		const uint32_t count = i == 0 ? set : i;
		for (uint32_t index = set != 0 ? 2 : 1; index <= count; index++) {
			const Moment m {count, index};
			if (away(m.At()) < least - 1e-4f) best = m, least = away(m.At());
		}
	}
	return best;
}

// What is asked for at once: the first picture of a set of `before`, which nobody sees (0: none), then `moment`.
struct Order {
	uint32_t before = 0;
	Moment   moment;
	bool     operator==(const Order&) const = default;
};

// The pair that ends with the last real frame: what the library was asked for between its two.
class Pair {
public:
	constexpr void Begin() { m_set = 0, m_closed = false; }
	// The picture for `t`. Its moment is none where there is none to be had: a real frame is nearer, or the pair is closed.
	constexpr Order For(float t) {
		const Order order {0, m_closed ? Moment {} : MomentNear(t, m_set)};
		return order.moment == Moment {} ? Order {} : Asked(order);
	}
	// What is left before the next frame may come: a picture nobody sees, or none.
	constexpr Order Rest() { return m_closed ? Order {} : Asked({0, m_set != 0 ? Moment {2, 2} : kHalfway}); }

private:
	constexpr Order Asked(Order order) {
		if (m_set == 0 && order.moment.index != 1) order.before = order.moment.count;
		m_set    = order.moment.count;
		m_closed = order.moment.index == order.moment.count;
		return order;
	}
	uint32_t m_set    = 1;    // the last one that was asked for; 0: the pair is not opened
	bool     m_closed = true; // (no frame yet: nothing is left of it)
};

} // namespace Picture::FrameGen::Helix
