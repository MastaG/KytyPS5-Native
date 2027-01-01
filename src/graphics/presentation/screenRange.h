#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_SCREENRANGE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_SCREENRANGE_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

// The refresh rates a screen takes with VRR, from what it says of itself (its EDID, which the kernel gives to every user; amdgpu's own answer, debugfs'
// vrr_range, is for root). Everything here comes from outside: each length is held against the block it lies in.
namespace Libs::VideoOut::Vrr {

struct ScreenRange {
	enum class Source : uint8_t { None, Amd, HdmiForum, RangeLimits };
	uint16_t min_hz = 0; // 0: not known
	uint16_t max_hz = 0; // 0: up to the rate of the mode in use
	Source   source = Source::None;
	[[nodiscard]] constexpr bool Known() const { return min_hz != 0; }
	constexpr bool               operator==(const ScreenRange&) const = default;
};

constexpr const char* SourceName(ScreenRange::Source source) {
	switch (source) {
		case ScreenRange::Source::Amd: return "its FreeSync block";
		case ScreenRange::Source::HdmiForum: return "its HDMI VRR block";
		case ScreenRange::Source::RangeLimits: return "its range limits";
		default: return "nothing";
	}
}

constexpr size_t EDID_BLOCK = 128;

constexpr bool EdidBlockSums(std::span<const uint8_t> block) {
	uint8_t sum = 0;
	for (const uint8_t b: block) sum = static_cast<uint8_t>(sum + b);
	return sum == 0;
}

// One data block of a CTA extension: `tag` and what follows the block's first byte. Vendor blocks (tag 3) begin with the vendor's number, lowest byte first. The
// HDMI Forum's fields lie in the same places in its vendor block and in the block of its own that later screens have (tag 7, 0x79, two reserved bytes).
constexpr ScreenRange RangeOfDataBlock(uint8_t tag, std::span<const uint8_t> data) {
	constexpr uint8_t VENDOR = 3, EXTENDED = 7, HDMI_FORUM_SINK = 0x79;
	const auto        starts = [&data](uint8_t a, uint8_t b, uint8_t c) { return data[0] == a && data[1] == b && data[2] == c; };
	if (data.size() < 3) return {};
	// AMD (00-00-1A): version, capabilities (bit 0: FreeSync), lowest, highest.
	if (tag == VENDOR && starts(0x1a, 0x00, 0x00) && data.size() >= 7 && (data[4] & 1) != 0 && data[5] != 0 && data[5] < data[6]) {
		return {data[5], data[6], ScreenRange::Source::Amd};
	}
	// HDMI Forum (C4-5D-D8): the tenth byte's low six bits are the lowest rate, its high two and the next byte the highest (0: the mode's).
	if (((tag == VENDOR && starts(0xd8, 0x5d, 0xc4)) || (tag == EXTENDED && data[0] == HDMI_FORUM_SINK)) && data.size() >= 10) {
		const uint16_t low = data[8] & 0x3f, high = static_cast<uint16_t>(((data[8] & 0xc0) << 2) | data[9]);
		if (low != 0 && (high == 0 || low < high)) return {low, high, ScreenRange::Source::HdmiForum};
	}
	return {};
}

// The screen's range; not Known where its EDID has none, is cut short, or does not add up. The FreeSync block goes first (a screen's range limits can be
// wider: 24 to 120 where FreeSync is 40 to 120), then HDMI's own VRR, then the range limits, which count only for a screen that says it takes any rate between them
// (the kernel's rule, drm_get_monitor_range). That bit means this from EDID 1.4 on, and another thing before.
constexpr ScreenRange RangeOfEdid(std::span<const uint8_t> edid) {
	constexpr uint8_t HEADER[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
	if (edid.size() < EDID_BLOCK || !std::equal(std::begin(HEADER), std::end(HEADER), edid.begin()) || !EdidBlockSums(edid.first(EDID_BLOCK))) return {};
	ScreenRange hdmi;
	const size_t blocks = edid.size() / EDID_BLOCK; // (all that the kernel gives: HDMI 2.1 screens with more than one extension may count only one in byte 126)
	for (size_t i = 1; i < blocks; i++) {
		const auto block = edid.subspan(i * EDID_BLOCK, EDID_BLOCK);
		// (a CTA extension of revision 3 on; byte 2 is where its data blocks end)
		if (block[0] != 0x02 || block[1] < 3 || block[2] < 4 || block[2] >= EDID_BLOCK || !EdidBlockSums(block)) continue;
		const size_t end = block[2];
		for (size_t at = 4; at < end;) {
			const size_t length = block[at] & 0x1f;
			if (at + 1 + length > end) break;
			const auto range = RangeOfDataBlock(block[at] >> 5, block.subspan(at + 1, length));
			if (range.source == ScreenRange::Source::Amd) return range;
			if (range.Known() && !hdmi.Known()) hdmi = range;
			at += 1 + length;
		}
	}
	if (hdmi.Known()) return hdmi;
	if (edid[18] != 1 || edid[19] < 4 || (edid[24] & 0x01) == 0) return {};
	for (size_t at = 54; at + 18 <= 126; at += 18) {
		const auto d = edid.subspan(at, 18);
		if (d[0] != 0 || d[1] != 0 || d[2] != 0 || d[3] != 0xfd || d[10] != 0x01) continue;
		// (byte 4: 255 more for the lowest and the highest rate)
		const uint16_t low = static_cast<uint16_t>(d[5] + ((d[4] & 0x01) != 0 ? 255 : 0)), high = static_cast<uint16_t>(d[6] + ((d[4] & 0x02) != 0 ? 255 : 0));
		if (low != 0 && low < high) return {low, high, ScreenRange::Source::RangeLimits};
	}
	return {};
}

// What the connected screens say together (`folder`: /sys/class/drm). A connector counts when a screen is on it and a picture goes to it. Two screens with different
// ranges: not known, as nothing says which of them the game is on.
struct Screens {
	ScreenRange range;
	int         on        = 0;     // how many count
	bool        differ    = false; // ... and say different things
	char        name[32] = {};     // the (first) connector: "DP-1"
	bool        operator==(const Screens& o) const {
		return range == o.range && on == o.on && differ == o.differ && std::equal(std::begin(name), std::end(name), std::begin(o.name));
	}
};
[[nodiscard]] Screens ReadScreens(const char* folder = "/sys/class/drm");

} // namespace Libs::VideoOut::Vrr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_SCREENRANGE_H_
