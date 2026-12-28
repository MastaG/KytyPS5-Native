#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// The devices that are linked with this machine, for Kyty's menu. No types of the library.
namespace Libs::Link {

struct LinkedDevice {
	std::string id;   // to unpair it by; empty: it came in by the secret file and is paired with nothing
	std::string name; // it chose that itself
	std::string kind; // empty: not known
	bool        connected = false;
	int64_t     seen_s    = 0; // since 1970; 0: not known
};

// The one that is connected first, then the others by name. Reads a file.
[[nodiscard]] std::vector<LinkedDevice> LinkedDevices();
// It is not let in any more, and goes if it is connected. False: that could not be written down, and the log says why.
bool Unpair(const std::string& id);

// When it was seen, by the days of this machine's calendar.
[[nodiscard]] inline std::string SeenText(const LinkedDevice& device, int64_t now_s) {
	if (device.connected) {
		return "Connected";
	}
	if (device.seen_s <= 0) {
		return "Not seen";
	}
	const auto day = [](int64_t s) {
		const std::time_t at = s;
		std::tm           local {};
		localtime_r(&at, &local);
		return (s + local.tm_gmtoff) / 86400;
	};
	const int64_t ago = day(now_s) - day(device.seen_s);
	return ago <= 0 ? "Seen today" : ago == 1 ? "Seen yesterday" : "Seen " + std::to_string(ago) + " days ago";
}

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_
