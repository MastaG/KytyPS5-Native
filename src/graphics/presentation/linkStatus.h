#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKSTATUS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKSTATUS_H_

#include "graphics/presentation/headsetLink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>

// Whether the link to a headset app is meant to be open, and what became of it. No graphics or OpenXR types: tested alone.
namespace Libs::Vr {

// KYTY_VR_LINK=<port> (1024 to 65535), or 1 for the usual port. Nothing or 0: no link.
struct LinkPort {
	bool     asked = false;
	uint16_t port  = 0; // 0 with `asked`: what was asked for is no port, so no app can come
};

[[nodiscard]] inline LinkPort LinkPortFrom(const char* env) {
	if (env == nullptr || env[0] == '\0') {
		return {};
	}
	char*      end  = nullptr;
	const long port = std::strtol(env, &end, 10);
	if (end == env || *end != '\0') {
		return {true, 0};
	}
	if (port == 0) {
		return {};
	}
	return {true, port == 1 ? Link::DEFAULT_PORT : port >= 1024 && port <= 65535 ? static_cast<uint16_t>(port) : uint16_t {0}};
}

struct LinkStatus {
	enum class Kind { NotAsked, NotRunning, Ready, Connected };
	Kind        kind = Kind::NotAsked;
	std::string text    = {}; // NotRunning: why; Connected: the name the app gave
	std::string version = {}; // of KytyLink's library, as "0.1.1"; empty: this build has none, or it is the headset app before it
};
// KytyLink's, or that of the headset app before it.
[[nodiscard]] LinkStatus GetLinkStatus();
// Goes up when the status changes, for the menu.
inline std::atomic<uint64_t> g_link_revision {0};
// KytyLink's app in a headset, while one is connected: the performance overlay has a position of its own there. ForArm: it can hang it at a hand or a sleeve, which an older one cannot.
enum class HeadsetApp : uint8_t { None, InView, ForArm };
inline std::atomic<HeadsetApp> g_headset_app {HeadsetApp::None};
// Called when such an app came or went, or the headset was switched on or off in the menu: the performance overlay has settings of its own while there is one.
inline std::atomic<void (*)(bool there)> g_headset_app_changed {nullptr};
inline void HeadsetAppChanged(bool switched_on) {
	if (const auto tell = g_headset_app_changed.load()) {
		tell(switched_on && g_headset_app != HeadsetApp::None);
	}
}
// Whether the device of KytyLink's app may end the title in Kyty's menu, and see the code of a new one (link/host.cpp). Asked when a button is pressed there, and for each picture with a code.
inline std::atomic<bool (*)()> g_app_may_leave {nullptr};
// The title has shown its first picture (videoOut.cpp), and when that was. A title's next program begins anew.
inline std::atomic<bool>    g_title_draws {false};
inline std::atomic<int64_t> g_title_drew_ms {0}; // steady clock

inline int64_t SteadyMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void TitleDraws() { // at each picture
	if (!g_title_draws.load(std::memory_order_relaxed)) {
		g_title_drew_ms = SteadyMs();
		g_title_draws   = true;
	}
}
// So long ago; -1: it has not shown any.
[[nodiscard]] inline int64_t SinceFirstPictureMs() {
	return g_title_draws ? SteadyMs() - g_title_drew_ms : -1;
}

// An app's name as the menu can show it: one line, not too long.
[[nodiscard]] inline std::string LinkAppName(const char* name) {
	constexpr size_t MOST = 32;
	std::string      out;
	for (; *name != '\0' && out.size() < MOST; name++) {
		const auto c = static_cast<unsigned char>(*name);
		if (c >= 0x20 && c != 0x7f) {
			out += *name;
		}
	}
	if (*name != '\0') { // (cut: not in the middle of a character)
		while (!out.empty() && (static_cast<unsigned char>(*name) & 0xc0) == 0x80) {
			--name;
			out.pop_back();
		}
	}
	return out;
}

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKSTATUS_H_
