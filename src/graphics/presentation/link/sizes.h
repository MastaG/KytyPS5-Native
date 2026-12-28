#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SIZES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SIZES_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

// How large a picture for an app is and how many of them a title makes. Plain numbers: tested alone.
namespace Libs::Link {

struct Size {
	uint32_t width = 0, height = 0;

	bool operator==(const Size&) const = default;
};

// The coder halves the colour each way, and each eye has to have a whole number of that.
[[nodiscard]] constexpr Size RoundedUp(Size size, bool eyes) {
	const uint32_t step = eyes ? 3u : 1u;
	return {(size.width + step) & ~step, (size.height + 1u) & ~1u};
}

// What a picture of the title's becomes within `room`: itself when it fits, else smaller in its own shape.
[[nodiscard]] constexpr Size FitInside(Size picture, Size room, bool eyes) {
	if (picture.width == 0 || picture.height == 0 || room.width == 0 || room.height == 0) {
		return {};
	}
	if (picture.width <= room.width && picture.height <= room.height) {
		return picture;
	}
	const uint32_t step   = eyes ? 3u : 1u;
	uint64_t       width  = room.width;
	uint64_t       height = uint64_t {picture.height} * room.width / picture.width;
	if (height > room.height) {
		height = room.height;
		width  = uint64_t {picture.width} * room.height / picture.height;
	}
	return {std::max(static_cast<uint32_t>(width) & ~step, step + 1u), std::max(static_cast<uint32_t>(height) & ~1u, 2u)};
}

// So many places of the title's picture go into one of the app's, each way: one more for each pixel of the source that has to be seen (the sampler takes
// two at a time, so none is left out).
[[nodiscard]] constexpr uint32_t Taps(uint32_t from, uint32_t to) {
	return to == 0 || from <= to ? 1u : std::min((from + to - 1u) / to, 8u);
}

// How large a picture may be for one app: anything, until there is no memory for a size that it wanted. Then three quarters of that one each way, and so on;
// after the fourth time in a row no picture is better.
class MostSize {
public:
	[[nodiscard]] constexpr Size Of(Size size, bool eyes) const { return m_refused == 0 ? size : FitInside(size, m_most, eyes); }
	// False: give it up.
	constexpr bool Refused(Size size) {
		m_most = {std::max(size.width * 3 / 4, 4u), std::max(size.height * 3 / 4, 2u)};
		return ++m_refused < TIMES;
	}
	constexpr void Made() { m_refused = std::min(m_refused, 1u); } // (what is too much stays so)

private:
	static constexpr uint32_t TIMES = 4;
	Size                      m_most;
	uint32_t                  m_refused = 0;
};

// Pictures that are recorded and wait for the coder, by the number of their image: in the order that they came in. Not for several threads.
template <int MOST>
class Waiting {
public:
	[[nodiscard]] constexpr bool IsEmpty() const { return m_count == 0; }
	[[nodiscard]] constexpr bool Has(int image) const { return std::find(m_images.begin(), m_images.begin() + m_count, image) != m_images.begin() + m_count; }
	constexpr void               Add(int image) { m_images[static_cast<size_t>(m_count++)] = image; } // (each image is in it once, so there is room)
	constexpr void               Clear() { m_count = 0; }

	struct Turn {
		int      image  = -1; // -1: nothing waits
		uint32_t passed = 0;  // so many before it have lost their turn
	};
	// The oldest: the GPU may not have finished it yet. Only when all images but one wait, the coder is behind: then the newest that `finished` says is ready.
	template <typename Finished>
	constexpr Turn Next(Finished finished) {
		if (m_count == 0) {
			return {};
		}
		int at = 0;
		while (m_count >= MOST - 1 && at + 1 < m_count && finished(m_images[static_cast<size_t>(at + 1)])) {
			at++;
		}
		const Turn turn {m_images[static_cast<size_t>(at)], static_cast<uint32_t>(at)};
		std::copy(m_images.begin() + at + 1, m_images.begin() + m_count, m_images.begin());
		m_count -= at + 1;
		return turn;
	}

private:
	std::array<int, MOST> m_images {};
	int                   m_count = 0;
};

// When a finished frame goes out. With the GPU as the limit a title's frames are not finished as evenly as they were begun: now and then one takes longer, and the
// next one is there right behind it. The display does not show that, for it is some frames behind. An app would show each at once, and that is seen as a stutter.
// After such a pair the frames go out by as much later as the late one was, a little less each time: they keep their distance, and as long as that lasts another
// late one is not seen. Frames that come evenly are not held back, nor those of a title that gets slower or faster. Times in microseconds.
class Evenly {
public:
	[[nodiscard]] constexpr uint64_t When(uint64_t finished_us) {
		const double finished = static_cast<double>(finished_us), took = finished - m_finished;
		if (m_finished == 0 || took > STILL) { // it begins, or stood still
			*this      = {};
			m_finished = m_due = finished;
			return finished_us;
		}
		m_every = m_every == 0 ? took : m_every; // from one to the next
		if (m_late > m_every / 8 && took < m_every - m_late / 2) {
			m_hold = std::max(m_hold, m_late);
		} else if (m_late > 0) { // not made up for: that is the title's pace now
			m_due = m_finished;
		}
		m_due += m_every;
		m_late     = std::max(finished - m_due, 0.0);
		m_due      = std::min(m_due, finished);
		m_every   += (std::min(took, m_every * 2) - m_every) / SLOW; // (a late one and the short time after it make up for each other)
		m_finished = finished;
		m_hold     = m_hold < m_every / 100 ? 0 : m_hold - m_hold / FADES;
		return static_cast<uint64_t>(std::clamp(m_due + m_hold, finished, finished + std::min(m_every, MOST)));
	}

private:
	static constexpr double STILL = 200000, MOST = 34000, SLOW = 32, FADES = 512;

	double m_finished = 0, m_due = 0, m_every = 0, m_late = 0, m_hold = 0;
};

// Whether the title's last frame is to be drawn once more for an app that has not got it. When it cannot be taken then, not again at each refresh: that costs a pass
// every time, and a slow network does not get faster by it. Any thread; `now` in microseconds.
class FrameWish {
public:
	static constexpr uint64_t AGAIN_US = 100000;

	void Wish() {
		m_from = 0;
		m_wish = true;
	}
	void Again() { m_wish = true; } // (one that was refused lately is not asked for any sooner)
	void Refused(uint64_t now) { m_from = now + AGAIN_US; }
	void Over() { m_wish = false; }
	[[nodiscard]] bool Is() const { return m_wish.load(std::memory_order_relaxed); }
	[[nodiscard]] bool Is(uint64_t now) const { return Is() && now >= m_from.load(std::memory_order_relaxed); }

private:
	std::atomic_bool      m_wish {false};
	std::atomic<uint64_t> m_from {0};
};

// How many pictures a second a title makes, as one of the rates screens have: the app is told, and each picture has that much time on its way. 60 until it is
// seen to be more; a title that makes fewer is sent as if it made 60, so that each one is there sooner.
class PictureRate {
public:
	// At each picture, `now` in microseconds. In 1000 seconds.
	uint32_t Step(uint64_t now) {
		constexpr uint64_t ROUND_US = 2000000;
		if (now - m_last > 200000) { // it stood still
			m_begin = now;
			m_count = 0;
		}
		m_last = now;
		if (now - m_begin >= ROUND_US) {
			const uint32_t rate = Of(uint64_t {m_count} * 1000000000u / (now - m_begin));
			m_rate              = rate > m_rate || rate == m_before ? rate : m_rate; // (less only when it is so twice)
			m_before            = rate;
			m_begin             = now;
			m_count             = 0;
		}
		m_count++;
		return m_rate;
	}
	[[nodiscard]] uint32_t Rate() const { return m_rate; }

private:
	[[nodiscard]] static uint32_t Of(uint64_t per_1000_s) {
		for (const uint32_t rate: {60000u, 72000u, 80000u, 90000u, 120000u, 144000u}) {
			if (per_1000_s <= rate + 1500u) {
				return rate;
			}
		}
		return 240000;
	}

	uint64_t m_begin = 0, m_last = 0;
	uint32_t m_count = 0, m_rate = 60000, m_before = 60000;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SIZES_H_
