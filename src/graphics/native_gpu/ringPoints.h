#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGPOINTS_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGPOINTS_H_

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace Libs::Graphics::NativeGpu {

// What waits for the GPU to get somewhere, by the ring that has to get there. A ring passes its points in the order they were
// pushed, and no ring waits for another: only the first point of each ring is ever asked about, however many wait behind it.
// A ring's storage doubles when it is full and stays: at most twice the points that ever waited there at a time.
template <typename Point>
class RingPoints {
public:
	static constexpr uint32_t kRings = 64;

	void Push(uint32_t ring, Point point) {
		Ring& r = m_rings[ring % kRings];
		if (r.count == r.items.size()) {
			r.Grow();
		}
		Item& item = r.At(r.count++);
		item.order = m_next++;
		item.point = std::move(point);
		m_waiting |= 1ull << (ring % kRings);
	}
	[[nodiscard]] bool Empty() const { return m_waiting == 0; }

	// Takes the points the GPU has passed, `passed(point)`, into `out`: of each ring those before its first one not passed,
	// all in the order they were pushed.
	template <typename Passed>
	void Take(const Passed& passed, std::vector<Point>* out) {
		uint64_t ready = 0; // rings whose first point is passed
		for (uint64_t rings = m_waiting; rings != 0; rings &= rings - 1) {
			const auto ring = static_cast<uint32_t>(std::countr_zero(rings));
			ready |= passed(m_rings[ring].At(0).point) ? 1ull << ring : 0u;
		}
		while (ready != 0) {
			const uint32_t ring = Earliest(ready);
			Ring&          r    = m_rings[ring];
			out->push_back(std::move(r.At(0).point));
			r.first = (r.first + 1) & (r.items.size() - 1);
			if (--r.count == 0) {
				m_waiting &= ~(1ull << ring);
				ready &= ~(1ull << ring);
			} else if (!passed(r.At(0).point)) {
				ready &= ~(1ull << ring);
			}
		}
	}

	// The first point of a ring, or of all that wait the one pushed first. Null: none.
	[[nodiscard]] Point* First(uint32_t ring) {
		return ((m_waiting >> (ring % kRings)) & 1u) != 0 ? &m_rings[ring % kRings].At(0).point : nullptr;
	}
	[[nodiscard]] Point* First() { return m_waiting != 0 ? First(Earliest(m_waiting)) : nullptr; }

	// f(ring, how many wait there, the first of them), for every ring with points.
	template <typename F>
	void ForEachRing(const F& f) {
		for (uint64_t rings = m_waiting; rings != 0; rings &= rings - 1) {
			const auto ring = static_cast<uint32_t>(std::countr_zero(rings));
			f(ring, m_rings[ring].count, std::as_const(m_rings[ring].At(0).point));
		}
	}

private:
	struct Item {
		uint64_t order = 0; // over all rings
		Point    point {};
	};
	struct Ring {
		std::vector<Item> items; // a power of two of them, used from `first` on, around the end
		size_t            first = 0;
		size_t            count = 0;

		Item& At(size_t i) { return items[(first + i) & (items.size() - 1)]; }
		void  Grow() {
			std::vector<Item> more(items.empty() ? 16 : items.size() * 2);
			for (size_t i = 0; i < count; i++) {
				more[i] = std::move(At(i));
			}
			items = std::move(more);
			first = 0;
		}
	};

	[[nodiscard]] uint32_t Earliest(uint64_t rings) { // the one of `rings` whose first point was pushed first
		auto best = static_cast<uint32_t>(std::countr_zero(rings));
		for (rings &= rings - 1; rings != 0; rings &= rings - 1) {
			const auto ring = static_cast<uint32_t>(std::countr_zero(rings));
			best            = m_rings[ring].At(0).order < m_rings[best].At(0).order ? ring : best;
		}
		return best;
	}

	std::array<Ring, kRings> m_rings;
	uint64_t                 m_waiting = 0; // rings with points
	uint64_t                 m_next    = 0;
};

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGPOINTS_H_
