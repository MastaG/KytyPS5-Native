#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETTINGS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETTINGS_H_

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

// What was asked of KytyLink (link.h), by the environment. The run script sets KYTY_KYTYLINK for the system's switch; the others are for tests and for
// finding out what a part costs. No types of the library: tested alone.
namespace Libs::Link {

inline constexpr uint16_t PORT = 47800; // TCP, for an app to knock at; the datagrams get a port of their own while one is there
// Whether new devices may always ask for a code, or only for a while after "Pair device" in the menu or the plugin. This line is the only place that says it.
inline constexpr bool     NEW_DEVICES_ALWAYS = false;
inline constexpr uint32_t ASK_SECONDS        = 120;

struct Settings {
	bool        on    = false; // KYTY_KYTYLINK=1
	bool        sound = true;  // KYTY_KYTYLINK_SOUND=0: it stays here
	bool        menu  = true;  // KYTY_KYTYLINK_MENU=0: Kyty's menu, messages and dialogs are on the TV only
	bool        eyes  = true;  // KYTY_KYTYLINK_EYES=0: a headset, too, is shown what the TV shows
	bool        pads  = true;  // KYTY_KYTYLINK_PADS=0: the app's controllers, a headset's too, do nothing here
	bool        hdr   = true;  // KYTY_KYTYLINK_HDR=0: the app gets SDR of an HDR title also when its screen shows HDR
	uint16_t    port  = PORT;  // KYTY_KYTYLINK_PORT
	std::string wrong;         // "KYTY_KYTYLINK_PORT=80x: ...", when that is no port: then it does not run at all, rather than at one that nobody asked for
	std::string at;            // KYTY_KYTYLINK_AT=<address without a port>, 127.0.0.1 or ::1 for instance: only there; empty: at this machine's addresses in the home network
	std::string tells_at;      // KYTY_KYTYLINK_TELLS_AT=<address:port>: says there and nowhere else where it is; empty: in the home network, and nowhere with an `at`
	std::string secret;        // KYTY_KYTYLINK_SECRET=<file>: who knows what is in it gets in without being paired; empty: the file "secret" in `folder`, if there is one
	std::string folder;        // of this machine's key and the list of devices
	bool        always_ask = NEW_DEVICES_ALWAYS;
	uint32_t    ask_s      = ASK_SECONDS;
};

// `env`: std::getenv, or a test's own.
template <typename Env>
[[nodiscard]] Settings SettingsFrom(Env env) {
	const auto word = [&env](const char* name) {
		const char* v = env(name);
		return std::string(v != nullptr ? v : "");
	};
	Settings s;
	s.on    = word("KYTY_KYTYLINK") == "1";
	s.sound = word("KYTY_KYTYLINK_SOUND") != "0";
	s.menu  = word("KYTY_KYTYLINK_MENU") != "0";
	s.eyes  = word("KYTY_KYTYLINK_EYES") != "0";
	s.pads  = word("KYTY_KYTYLINK_PADS") != "0";
	s.hdr   = word("KYTY_KYTYLINK_HDR") != "0";
	s.at    = word("KYTY_KYTYLINK_AT");
	s.tells_at = word("KYTY_KYTYLINK_TELLS_AT");
	s.secret   = word("KYTY_KYTYLINK_SECRET");
	if (const std::string port = word("KYTY_KYTYLINK_PORT"); !port.empty()) {
		char*      end = nullptr;
		const long n   = std::strtol(port.c_str(), &end, 10);
		if (*end == '\0' && n >= 1024 && n <= 65535) {
			s.port = static_cast<uint16_t>(n);
		} else {
			s.wrong = "KYTY_KYTYLINK_PORT=" + port + ": no port from 1024 to 65535";
		}
	}
	const std::string config = word("XDG_CONFIG_HOME"), home = word("HOME");
	s.folder = (!config.empty() ? config : (!home.empty() ? home : std::string(".")) + "/.config") + "/KytyPS5-Native/kytylink.d";
	return s;
}

// This start's, read once.
[[nodiscard]] inline const Settings& Asked() {
	static const Settings settings = SettingsFrom([](const char* name) { return std::getenv(name); });
	return settings;
}

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETTINGS_H_
