#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETTINGS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SETTINGS_H_

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

// What was asked of KytyLink (link.h), by the environment. The run script sets KYTY_KYTYLINK for the system's switch; the others are for tests and for
// finding out what a part costs. No types of the library: tested alone.
namespace Libs::Link {

inline constexpr char     GOES_ON[] = "KYTY_KYTYLINK_GOES_ON";
inline constexpr uint16_t PORT = 47800; // TCP, for an app to knock at; the datagrams get a port of their own while one is there

struct Settings {
	bool        on    = false; // KYTY_KYTYLINK=1
	bool        sound = true;  // KYTY_KYTYLINK_SOUND=0: it stays here
	bool        surround = false; // KYTY_KYTYLINK_SURROUND=1: an app whose device has 5.1 or 7.1 gets the title's sound in that, and the title is told those loudspeakers
	bool        menu  = true;  // KYTY_KYTYLINK_MENU=0: Kyty's menu, messages and dialogs are on the TV only
	bool        eyes  = true;  // KYTY_KYTYLINK_EYES=0: a headset, too, is shown what the TV shows
	bool        pads  = true;  // KYTY_KYTYLINK_PADS=0: the app's controllers, a headset's too, do nothing here
	bool        hdr   = true;  // KYTY_KYTYLINK_HDR=0: the app gets SDR of an HDR title also when its screen shows HDR
	bool        rate  = true;  // KYTY_KYTYLINK_RATE=0: the app's frame rate is no limit for the title
	bool        colour = true; // KYTY_KYTYLINK_COLOUR=0: pictures go out in 4:2:0 also when the app asks for full colour
	bool        fine  = true;  // KYTY_KYTYLINK_BITS=8: 8 bits a colour. Else a headset gets 10 bits a colour when the title draws them so and the app can take them
	bool        due   = true;  // KYTY_KYTYLINK_DUE=0: the app is not told when a picture went to the display here, and shows each as it comes
	bool        service = true; // KYTY_KYTYLINK_SERVICE=0: the title does not look for the service (atService.h), and has the door itself when that leaves it
	bool        by_pass = false; // KYTY_KYTYLINK_PASS=1: a screen's picture is made by a compute pass and not drawn (pictureCompute.h)
	bool        goes_on = false; // KYTY_KYTYLINK_GOES_ON=1: this title was there a moment ago, and an app may wait for it. From the program before it, or the run script
	uint16_t    port  = PORT;  // KYTY_KYTYLINK_PORT
	std::string wrong;         // "KYTY_KYTYLINK_PORT=80x: ...", when that is no port: then it does not run at all, rather than at one that nobody asked for
	std::string at;            // KYTY_KYTYLINK_AT=<address without a port>, 127.0.0.1 or ::1 for instance: only there; empty: at this machine's addresses in the home network
	std::string tells_at;      // KYTY_KYTYLINK_TELLS_AT=<address:port>: says there and nowhere else where it is; empty: in the home network, and nowhere with an `at`
	std::string secret;        // KYTY_KYTYLINK_SECRET=<file>: who knows what is in it gets in without being paired; empty: the file "secret" in `folder`, if there is one
	std::string folder;        // of this machine's key, the list of devices and whether new ones may ask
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
	s.surround = word("KYTY_KYTYLINK_SURROUND") == "1";
	s.menu  = word("KYTY_KYTYLINK_MENU") != "0";
	s.eyes  = word("KYTY_KYTYLINK_EYES") != "0";
	s.pads  = word("KYTY_KYTYLINK_PADS") != "0";
	s.hdr   = word("KYTY_KYTYLINK_HDR") != "0";
	s.rate   = word("KYTY_KYTYLINK_RATE") != "0";
	s.colour = word("KYTY_KYTYLINK_COLOUR") != "0";
	s.fine   = word("KYTY_KYTYLINK_BITS") != "8";
	s.due     = word("KYTY_KYTYLINK_DUE") != "0";
	s.service = word("KYTY_KYTYLINK_SERVICE") != "0";
	s.by_pass = word("KYTY_KYTYLINK_PASS") == "1";
	s.goes_on = word(GOES_ON) == "1";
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
