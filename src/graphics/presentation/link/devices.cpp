#include "graphics/presentation/link/devices.h"

#include "session/calendar.h"

#include <algorithm>

namespace Libs::Link {

std::vector<LinkedDevice> ListOf(std::span<const KytyLink::PairedDevice> devices, const std::string& by_secret, uint64_t now_s) {
	std::vector<LinkedDevice> out;
	for (const auto& d: devices) {
		out.push_back({.id = KytyLink::TextOf(d.key).data(), .name = d.name.data(), .connected = d.connected, .days = KytyLink::DaysBetween(d.seen_s, now_s)});
	}
	if (!by_secret.empty()) {
		out.push_back({.id = {}, .name = by_secret, .connected = true, .days = 0});
	}
	std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.connected != b.connected ? a.connected : a.name < b.name; });
	return out;
}

} // namespace Libs::Link
