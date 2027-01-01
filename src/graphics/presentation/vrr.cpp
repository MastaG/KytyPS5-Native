#include "graphics/presentation/vrr.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>
#include <xcb/xcb.h>
#endif

namespace Libs::VideoOut::Vrr {

namespace {

std::atomic<bool>     g_gamescope_vrr {false};
std::atomic<bool>     g_gamescope_says {false}; // gamescope says whether VRR is in use
std::atomic<uint32_t> g_display_hz {0};
std::atomic<uint32_t> g_fps_limit {0};
std::atomic<float>    g_window_hz {0};
std::atomic<bool>     g_pegged {false};
std::atomic<bool>     g_headset {false};
std::atomic<uint32_t> g_screen_range {0}; // lowest << 16 | highest (ScreenRange)
const char*           g_screens_folder = "/sys/class/drm"; // (a test has its own)
std::once_flag        g_started;

// KYTY_VRR: -1 unset (follow gamescope), 0 off, 1 on.
int Mode() {
	static const int mode = [] {
		const char* v = std::getenv("KYTY_VRR");
		if (v == nullptr || v[0] == '\0') {
			return -1;
		}
		return v[0] == '0' ? 0 : 1;
	}();
	return mode;
}

ScreenRange RangeNow() {
	const uint32_t both = g_screen_range.load(std::memory_order_relaxed);
	return {static_cast<uint16_t>(both >> 16), static_cast<uint16_t>(both & 0xffff)};
}

std::string Words(const TitleRange& told) {
	return told.Vrr() ? std::to_string(told.min_hz) + " to " + std::to_string(told.max_hz) + " Hz" : "no VRR";
}
// Reads the screen's range again, and says what comes of it when that is something else than before. One thread at a time (Start, or the one it starts).
void LookAtScreens() {
	static std::string said;
	const Screens      now = ReadScreens(g_screens_folder);
	g_screen_range.store(static_cast<uint32_t>(now.range.min_hz) << 16 | now.range.max_hz, std::memory_order_relaxed);
	std::string line;
	if (now.range.Known()) {
		line = std::string("the screen (") + now.name + ") takes " + std::to_string(now.range.min_hz) + " to " +
		       (now.range.max_hz != 0 ? std::to_string(now.range.max_hz) : std::string("its mode's")) + " Hz with VRR (" + SourceName(now.range.source) + ")";
	} else {
		line = now.on == 0 ? "no screen is found" : now.differ ? "the screens in use have different VRR ranges" : std::string("the screen (") + now.name + ") names no VRR range";
	}
	const Tell     tell = Telling();
	const uint32_t hz   = DisplayHz();
	line += std::string("; KYTY_VRR_TELL_TITLE=") + (tell == Tell::Clamped ? "clamped" : "console") + ": with VRR in use a title is told " + Words(RangeFor(tell, now.range, hz, false)) +
	        ", in its 120 Hz mode " + Words(RangeFor(tell, now.range, hz, true));
	if (line == said) return;
	std::fprintf(stderr, "video out: %s\n", line.c_str());
	said = std::move(line);
}
// Whether anybody needs to know the range.
bool RangeMatters() {
	return TellsTitle() && Mode() != 0;
}

#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT

xcb_atom_t Atom(xcb_connection_t* conn, const char* name) {
	auto* reply = xcb_intern_atom_reply(conn, xcb_intern_atom(conn, 0, static_cast<uint16_t>(std::strlen(name)), name),
	                                    nullptr);
	if (reply == nullptr) {
		return XCB_ATOM_NONE;
	}
	const xcb_atom_t atom = reply->atom;
	std::free(reply);
	return atom;
}

// A CARDINAL of the root window; false when it is not set.
bool Cardinal(xcb_connection_t* conn, xcb_window_t root, xcb_atom_t atom, uint32_t* value) {
	auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, root, atom, XCB_ATOM_CARDINAL, 0, 1), nullptr);
	if (reply == nullptr) {
		return false;
	}
	const bool ok = reply->format == 32 && xcb_get_property_value_length(reply) >= 4;
	if (ok) {
		std::memcpy(value, xcb_get_property_value(reply), sizeof(*value));
	}
	std::free(reply);
	return ok;
}

// gamescope's root window on one X display, on a connection of its own (xcb is thread-safe; SDL's Xlib
// display stays the window's).
struct Root {
	xcb_connection_t* conn     = nullptr;
	xcb_window_t      root     = 0;
	xcb_atom_t        feedback = XCB_ATOM_NONE;
	xcb_atom_t        refresh  = XCB_ATOM_NONE;
	xcb_atom_t        limit    = XCB_ATOM_NONE;
	std::string       name;

	bool Connect(const std::string& display) {
		conn = xcb_connect(display.c_str(), nullptr);
		if (xcb_connection_has_error(conn) != 0) {
			Close();
			return false;
		}
		const xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
		if (screen == nullptr) {
			Close();
			return false;
		}
		root     = screen->root;
		feedback = Atom(conn, "GAMESCOPE_VRR_FEEDBACK");
		refresh  = Atom(conn, "GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK");
		limit    = Atom(conn, "GAMESCOPE_FPS_LIMIT");
		name     = display;
		return true;
	}
	void Close() {
		if (conn != nullptr) {
			xcb_disconnect(conn);
		}
		conn = nullptr;
	}
	// gamescope keeps its state on this root window.
	bool HasState() {
		uint32_t value = 0;
		return Cardinal(conn, root, refresh, &value) || Cardinal(conn, root, feedback, &value);
	}
};

// Where gamescope keeps its state: KYTYPS5_ROOT_DISPLAY (the launcher's name for gamescope's root
// Xwayland) when set; otherwise $DISPLAY, or :0 when $DISPLAY's root has none of it (a title on the
// game Xwayland of gamescope, whose state is on its first one). Empty: no X display at all.
Root FindRoot() {
	std::vector<std::string> names;
	if (const char* forced = std::getenv("KYTYPS5_ROOT_DISPLAY"); forced != nullptr && forced[0] != '\0') {
		names.emplace_back(forced);
	} else {
		if (const char* display = std::getenv("DISPLAY"); display != nullptr && display[0] != '\0') {
			names.emplace_back(display);
		}
		if (std::find(names.begin(), names.end(), ":0") == names.end()) {
			names.emplace_back(":0");
		}
	}
	Root found;
	for (const auto& name: names) {
		Root root;
		if (!root.Connect(name)) {
			continue;
		}
		if (root.HasState()) {
			found.Close();
			return root;
		}
		if (found.conn == nullptr) {
			found = root;
		} else {
			root.Close();
		}
	}
	return found;
}

// What gamescope says of its display now. A value that is not set, or not a CARDINAL, is 0.
struct Said {
	uint32_t vrr = 0, hz = 0, limit = 0;
	bool     says = false; // it has an answer about VRR
};
Said Ask(const Root& root) {
	Said said;
	said.says = Cardinal(root.conn, root.root, root.feedback, &said.vrr);
	(void)Cardinal(root.conn, root.root, root.refresh, &said.hz);
	(void)Cardinal(root.conn, root.root, root.limit, &said.limit);
	return said;
}
// ... is what the timing goes by from here on. True: the frame limit is another one than before.
bool Take(const Said& said) {
	g_display_hz.store(said.hz, std::memory_order_relaxed);
	g_gamescope_vrr.store(said.vrr != 0, std::memory_order_relaxed);
	g_gamescope_says.store(said.says, std::memory_order_relaxed);
	return g_fps_limit.exchange(said.limit, std::memory_order_relaxed) != said.limit;
}

void Poll() {
	bool     logged   = false;
	bool     last_vrr = false;
	uint32_t last_hz  = 0;
	for (;;) {
		Root root = FindRoot();
		if (root.conn == nullptr) {
			if (RangeMatters()) LookAtScreens();
			break;
		}
		// Without gamescope's state on any display, the search runs again every 10 s (gamescope may
		// come up later); on the display that has it, polling goes on as long as the connection.
		const bool has_state = root.HasState();
		for (int polls = 0; xcb_connection_has_error(root.conn) == 0 && (has_state || polls < 10); polls++) {
			const Said     said = Ask(root);
			const uint32_t hz   = said.hz;
			const bool     vrr  = said.vrr != 0;
			if (Take(said)) {
				std::fprintf(stderr, "video out: gamescope's frame limit is %u (0: none)%s\n", said.limit,
				             ByDisplay() ? "" : " (KYTY_DISPLAY_PACE=0: pictures are not timed by it)");
			}
			if (!logged || vrr != last_vrr || hz != last_hz) {
				std::fprintf(stderr, "video out: gamescope reports VRR %s, display at %u Hz (root window of %s)%s\n",
				             vrr ? "in use" : "not in use", hz, root.name.c_str(),
				             Mode() == 1 ? " (KYTY_VRR=1: VRR timing on)" : Mode() == 0 ? " (KYTY_VRR=0: VRR timing off)" : (vrr ? ": flips are timed for VRR" : ""));
				logged   = true;
				last_vrr = vrr;
				last_hz  = hz;
			}
			if (RangeMatters() && polls % 10 == 0) LookAtScreens(); // (another screen may be on by now)
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}
		const bool lost = xcb_connection_has_error(root.conn) != 0;
		root.Close();
		if (lost) {
			break;
		}
	}
	(void)Take({});
	if (logged) {
		std::fprintf(stderr, "video out: the connection to gamescope's root window is lost\n");
	}
}

#endif

} // namespace

bool Active() {
	if (g_pegged.load(std::memory_order_relaxed) || g_headset.load(std::memory_order_relaxed)) {
		return false;
	}
	const int mode = Mode();
	return mode == 1 || (mode < 0 && g_gamescope_vrr.load(std::memory_order_relaxed));
}

bool InUseOnDisplay() {
	return g_gamescope_vrr.load(std::memory_order_relaxed);
}

Tell Telling() {
	static const Tell tell = [] {
		const char* value = std::getenv("KYTY_VRR_TELL_TITLE");
		if (value == nullptr) value = "";
		if (!TellKnown(value)) std::fprintf(stderr, "video out: KYTY_VRR_TELL_TITLE=%s is none of clamped, console and off: clamped it is\n", value);
		return TellFrom(value);
	}();
	return tell;
}
TitleRange Told(bool high_rate) {
	const bool in_use = Mode() != 0 && (g_gamescope_says.load(std::memory_order_relaxed) ? InUseOnDisplay() : Mode() == 1);
	return in_use && !g_headset.load(std::memory_order_relaxed) ? RangeFor(Telling(), RangeNow(), DisplayHz(), high_rate) : TitleRange {};
}

uint32_t DisplayHz() {
	return KnownHz(g_display_hz.load(std::memory_order_relaxed), g_window_hz.load(std::memory_order_relaxed));
}

uint32_t FrameLimit() {
	return ByDisplay() ? g_fps_limit.load(std::memory_order_relaxed) : 0;
}
double PictureHz() {
	return PictureHz(DisplayHz(), LowerLimit(FrameLimit(), g_app_hz.load(std::memory_order_relaxed)), InUseOnDisplay());
}

bool ByDisplayFrom(const char* value) {
	return value == nullptr || value[0] != '0';
}
bool ByDisplay() {
	static const bool by_display = ByDisplayFrom(std::getenv("KYTY_DISPLAY_PACE"));
	return by_display;
}

void NoteWindowDisplayHz(float hz) {
	if (g_window_hz.exchange(hz, std::memory_order_relaxed) != hz && hz > 0) {
		std::fprintf(stderr, "video out: the window's display is at %.2f Hz (gamescope's own report goes before it)\n", static_cast<double>(hz));
	}
}

void SetPegged(bool pegged) {
	static std::atomic<int> said {0}; // (the first 200 changes of a run, as of the flip rate)
	if (g_pegged.exchange(pegged, std::memory_order_relaxed) != pegged && said.load(std::memory_order_relaxed) < 200) {
		std::fprintf(stderr, "video out: the title %s the output %s a fixed rate%s\n", pegged ? "pegs" : "unpegs", pegged ? "to" : "from",
		             said.fetch_add(1, std::memory_order_relaxed) == 199 ? "; further changes are not logged" : "");
	}
}

void SetHeadset(bool on) {
	g_headset.store(on, std::memory_order_relaxed);
}

void Start() {
	std::call_once(g_started, [] {
		if (Mode() == 1) {
			std::fprintf(stderr, "video out: KYTY_VRR=1: flips are timed for VRR\n");
		}
		if (!RangeMatters()) {
			std::fprintf(stderr, "video out: %s: the title is told of no VRR\n", TellsTitle() ? "KYTY_VRR=0" : "KYTY_VRR_TELL_TITLE=off");
		}
#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
		if (std::getenv("DISPLAY") != nullptr || std::getenv("KYTYPS5_ROOT_DISPLAY") != nullptr) {
			// Never joined: a connection that blocks holds only this thread, until the process ends.
			std::thread(Poll).detach();
			return;
		}
#endif
		if (RangeMatters()) LookAtScreens();
	});
}

} // namespace Libs::VideoOut::Vrr
