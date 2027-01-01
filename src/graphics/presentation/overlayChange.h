#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYCHANGE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYCHANGE_H_

#include "graphics/presentation/headsetLink.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

// What of Kyty's overlay goes to a headset app, how large and how often (headsetOverlay.h). No graphics types.
namespace Libs::Vr {

struct OverlaySize {
	uint32_t width = 0, height = 0;

	bool operator==(const OverlaySize&) const = default;
};

// The overlay is laid out for the TV's frame, its texts from the frame's height. For a headset it is drawn at most
// this wide: spread over 60 degrees of view that is 32 pixels a degree, more than today's headsets show, so a 4K layout
// loses nothing there (its smallest texts, 40 pixels, get 20) and takes a quarter of the memory and of the comparing.
inline constexpr uint32_t MOST_OVERLAY_WIDTH = 1920;

[[nodiscard]] inline OverlaySize OverlaySizeFor(uint32_t width, uint32_t height, uint32_t most_width = MOST_OVERLAY_WIDTH) {
	if (width == 0 || height == 0) {
		return {};
	}
	const double scale = std::min({1.0, static_cast<double>(most_width) / width, static_cast<double>(Link::MAX_OVERLAY_SIZE) / height});
	const auto   side  = [scale](uint32_t v) { return std::max(1u, static_cast<uint32_t>(std::lround(v * scale))); };
	return {side(width), side(height)};
}

struct OverlayPart {
	uint32_t x = 0, y = 0, width = 0, height = 0;

	bool operator==(const OverlayPart&) const = default;
};

// The performance overlay alone, for an app that hangs it at a hand, a sleeve or an edge of what the player sees. Without a width: it is among the rest, or not shown.
struct OverlayFigures {
	OverlayPart part;
	enum class Hangs : uint8_t { InView, LeftHand, RightHand, LeftSleeve, RightSleeve, TopLeft, TopCenter, TopRight, BottomRight, BottomCenter, BottomLeft } at = Hangs::InView; // KytyLink::OverlayAt
	uint32_t width_mm = 0; // there; at an edge as seen from 1.5 m

	bool operator==(const OverlayFigures&) const = default;
};

// The smallest rectangle around everything that differs between two pictures without gaps between the rows.
[[nodiscard]] inline std::optional<OverlayPart> ChangedPart(const uint8_t* before, const uint8_t* now, OverlaySize size) {
	const size_t row  = size_t {size.width} * 4;
	const auto   same = [&](uint32_t y) { return std::memcmp(before + row * y, now + row * y, row) == 0; };
	uint32_t     top = 0, bottom = size.height;
	while (top < bottom && same(top)) {
		top++;
	}
	if (top == bottom) {
		return std::nullopt;
	}
	while (same(bottom - 1)) {
		bottom--;
	}
	uint32_t left = size.width, right = 0;
	for (uint32_t y = top; y < bottom; y++) {
		const auto differs = [a = before + row * y, b = now + row * y](uint32_t x) { return std::memcmp(a + size_t {x} * 4, b + size_t {x} * 4, 4) != 0; };
		uint32_t   first   = 0; // (only what lies outside the columns known already is looked at)
		while (first < left && !differs(first)) {
			first++;
		}
		left          = first;
		uint32_t last = size.width;
		while (last > right && !differs(last - 1)) {
			last--;
		}
		right = last;
	}
	return OverlayPart {left, top, right - left, bottom - top};
}

// The messages, in their order. The first picture after nothing or after another size goes whole, as one message; later
// ones as the part that changed, a large one in bands, so that the title's pictures get onto the wire in between.
class OverlayOrder {
public:
	static constexpr uint32_t BAND_BYTES = 512 * 1024; // before coding

	[[nodiscard]] bool Whole(OverlaySize size) const { return m_size != size; }
	[[nodiscard]] bool Shows() const { return m_size != OverlaySize {}; }

	[[nodiscard]] std::vector<Link::Overlay> Show(OverlaySize size, std::optional<OverlayPart> changed, bool wants_input) {
		std::vector<Link::Overlay> out;
		if (size.width == 0 || size.height == 0 || size.width > Link::MAX_OVERLAY_SIZE || size.height > Link::MAX_OVERLAY_SIZE) {
			return out;
		}
		uint32_t band = size.height;
		if (Whole(size)) {
			changed = OverlayPart {0, 0, size.width, size.height};
		} else if (changed) {
			band = std::max(1u, BAND_BYTES / (changed->width * 4));
		} else if (wants_input != m_wants_input) {
			changed = OverlayPart {0, 0, 1, 1}; // (a message has a part; this one says only what it is for)
		} else {
			return out;
		}
		m_size        = size;
		m_wants_input = wants_input;
		for (uint32_t y = 0; y < changed->height; y += band) {
			auto& o       = out.emplace_back();
			o.number      = ++m_number;
			o.width       = size.width;
			o.height      = size.height;
			o.x           = changed->x;
			o.y           = changed->y + y;
			o.part_width  = changed->width;
			o.part_height = std::min(band, changed->height - y);
			o.wants_input = wants_input ? 1 : 0;
		}
		return out;
	}

	// That there is nothing to show any more: once.
	[[nodiscard]] std::optional<Link::Overlay> Gone() {
		if (!Shows()) {
			return std::nullopt;
		}
		m_size        = {};
		m_wants_input = false;
		Link::Overlay o;
		o.number = ++m_number;
		return o;
	}

private:
	OverlaySize m_size;
	bool        m_wants_input = false;
	uint64_t    m_number      = 0;
};

// When the next picture may be drawn, in microseconds of any clock: 30 a second, less often when they are hard to code
// (a title's splash), so that they leave the wire to the title's pictures.
class OverlayPace {
public:
	static constexpr int64_t STEP = 1000000 / 30;
	static constexpr int64_t EARLY = 8000; // a vblank that comes a little early or late does not cost a turn
	static constexpr int64_t BYTES_A_SECOND = 10000000;

	[[nodiscard]] bool Due(int64_t now) const { return now >= m_due; }
	void               Taken(int64_t now) { m_due = std::max(m_due, now - EARLY) + STEP; }
	void               Sent(int64_t now, size_t bytes) { m_due = std::max(m_due, now + static_cast<int64_t>(bytes) * 1000000 / BYTES_A_SECOND); }

private:
	int64_t m_due = INT64_MIN / 2;
};

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYCHANGE_H_
