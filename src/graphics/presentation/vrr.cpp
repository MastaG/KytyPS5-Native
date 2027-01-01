#include "graphics/presentation/vrr.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <future>
#include <memory>
#include <thread>
#include <unistd.h>
#include <utility>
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
std::atomic<uint32_t> g_vblank_hz {0};
std::atomic<int64_t>  g_peg_changed {0}; // when the title pegged or unpegged last; steady clock, ns
std::atomic<bool>     g_left_vrr {false}; // the screen is out of VRR for the title's fixed rate, and only for that: the title is still told of VRR (Told)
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
int64_t SteadyNs() {
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool PegReachesDisplay() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_VRR_PEG_DISPLAY");
		return v != nullptr && v[0] == '1';
	}();
	return on;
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

// Whether the property is Kyty's own 0 (HELD_MARK).
bool IsHeld(xcb_connection_t* conn, xcb_window_t root, xcb_atom_t atom) {
	auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, root, atom, XCB_ATOM_CARDINAL, 0, 2), nullptr);
	if (reply == nullptr) return false;
	uint32_t   value[2] {};
	const bool two = reply->type == XCB_ATOM_CARDINAL && reply->format == 32 && xcb_get_property_value_length(reply) >= 8;
	if (two) std::memcpy(value, xcb_get_property_value(reply), sizeof(value));
	std::free(reply);
	return two && value[0] == 0 && value[1] == HELD_MARK;
}

// gamescope's root window on one X display, on a connection of its own (xcb is thread-safe; SDL's Xlib
// display stays the window's).
struct Root {
	xcb_connection_t* conn     = nullptr;
	xcb_window_t      root     = 0;
	xcb_atom_t        feedback = XCB_ATOM_NONE;
	xcb_atom_t        refresh  = XCB_ATOM_NONE;
	xcb_atom_t        limit    = XCB_ATOM_NONE;
	xcb_atom_t        enabled  = XCB_ATOM_NONE;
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
		enabled  = Atom(conn, "GAMESCOPE_VRR_ENABLED");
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

// The title's fixed rate on the screen (KYTY_VRR_PEG_DISPLAY). Poll's thread has it; g_hold_mutex is for the emulator's end, which may come meanwhile.
struct Hold {
	bool    held = false, said_unfit = false;
	int64_t given_up = -1; // g_peg_changed of the peg during which somebody else wrote the property
	int64_t back_at  = 0;  // VRR was asked for again and has not come yet; 0: no
};
std::mutex              g_hold_mutex;
bool                    g_ends = false; // the emulator: nothing is asked any more
std::mutex              g_wake_mutex;
std::condition_variable g_wake;
bool                    g_woken = false;
void Wake() {
	{
		std::lock_guard lock(g_wake_mutex);
		g_woken = true;
	}
	g_wake.notify_one();
}

void AskVrr(const Root& root, bool on) {
	const uint32_t value[] = {on ? 1u : 0u, HELD_MARK};
	xcb_change_property(root.conn, XCB_PROP_MODE_REPLACE, root.root, root.enabled, XCB_ATOM_CARDINAL, 32, on ? 1 : 2, value);
	xcb_flush(root.conn);
}
// Until gamescope has done what it was asked, or 400 ms: it took 60 (3.17.1).
void AwaitVrr(const Root& root, bool on) {
	for (int i = 0; i < 20 && (Ask(root).vrr != 0) != on; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}
// An emulator before this one (a game's, or this title's program before it started another) ended while it had the screen out of VRR.
bool PutLeftoverBack(const Root& root) {
	if (!IsHeld(root.conn, root.root, root.enabled)) return false;
	AskVrr(root, true);
	std::fprintf(stderr, "video out: VRR was still off for a fixed rate from before this start: it is asked on again\n");
	return true;
}

HoldStep HoldRound(const Root& root, Hold& hold) {
	const std::lock_guard lock(g_hold_mutex);
	if (g_ends) return HoldStep::None;
	const int64_t  changed = g_peg_changed.load(std::memory_order_relaxed);
	const bool     pegged = g_pegged.load(std::memory_order_relaxed), headset = g_headset.load(std::memory_order_relaxed);
	const uint32_t hz = DisplayHz(), vblank = g_vblank_hz.load(std::memory_order_relaxed);
	const bool     fits = FixedRateFits(hz, vblank);
	const Said     said = Ask(root);
	HoldNow        now {.wanted   = pegged && fits && PegReachesDisplay() && Mode() != 0 && !headset,
	                    .stood    = static_cast<double>(SteadyNs() - changed) * 1e-9,
	                    .at_once  = pegged || headset,
	                    .held     = hold.held,
	                    .ours     = hold.held && IsHeld(root.conn, root.root, root.enabled),
	                    .given_up = hold.given_up == changed,
	                    .in_use   = said.vrr != 0};
	if (uint32_t value = 0; Cardinal(root.conn, root.root, root.enabled, &value)) now.enabled = value;
	if (pegged && !fits && now.in_use && !hold.said_unfit && hz != 0 && vblank != 0) {
		hold.said_unfit = true;
		std::fprintf(stderr, "video out: the screen stays in VRR at the title's fixed rate: its %u Hz are no multiple of %u\n", hz, vblank);
	}
	// What the title is told goes by the screen alone again once VRR is back, or does not come.
	if (hold.back_at != 0 && (now.in_use || SteadyNs() - hold.back_at > 2'000'000'000)) {
		hold.back_at = 0;
		if (!hold.held) {
			(void)Take(said);
			g_left_vrr.store(false, std::memory_order_relaxed);
		}
	}
	const HoldStep step = HoldNext(now);
	switch (step) {
		case HoldStep::None: return step;
		case HoldStep::Leave:
			hold.held    = true;
			hold.back_at = 0;
			g_left_vrr.store(true, std::memory_order_relaxed);
			AskVrr(root, false);
			break;
		case HoldStep::GiveUp: hold.given_up = changed; [[fallthrough]];
		case HoldStep::Back:
			hold.held    = false;
			hold.back_at = SteadyNs();
			if (step == HoldStep::Back) AskVrr(root, true);
			break;
	}
	static int lines = 0;
	if (lines++ < 100) {
		std::fprintf(stderr, "video out: the screen %s\n",
		             step == HoldStep::Leave  ? "is asked to leave VRR for the title's fixed rate (KYTY_VRR_PEG_DISPLAY=0: it stays)"
		             : step == HoldStep::Back ? "is asked back to VRR"
		                                      : "had its VRR set by somebody else during the title's fixed rate: it stays as they set it");
	}
	return step;
}

// Until gamescope's state is looked at again: a second, less once something has changed about the title's fixed rate. Without one it asks nothing.
void Rest(const Root& root, Hold& hold) {
	using Clock      = std::chrono::steady_clock;
	const auto until = Clock::now() + std::chrono::seconds(1);
	while (Clock::now() < until && xcb_connection_has_error(root.conn) == 0) {
		const auto due = Clock::time_point(std::chrono::nanoseconds(g_peg_changed.load(std::memory_order_relaxed))) +
		                 std::chrono::milliseconds(static_cast<int>(HOLD_AFTER * 1000) + 5);
		const bool pegged = g_pegged.load(std::memory_order_relaxed);
		if (hold.held || hold.back_at != 0 || (pegged && Clock::now() >= due)) {
			if (const HoldStep step = HoldRound(root, hold); step != HoldStep::None) {
				if (step != HoldStep::GiveUp) AwaitVrr(root, step == HoldStep::Back);
				return; // (the timing is to go by it at once)
			}
		}
		const auto       next = pegged != hold.held && due > Clock::now() ? std::min(until, due) : until;
		std::unique_lock lock(g_wake_mutex);
		g_wake.wait_until(lock, next, [] { return g_woken; });
		g_woken = false;
	}
}

// The emulator ends, in whatever state the title is: VRR goes back on if Kyty has it off. On a connection of its own, since Poll's thread is still there, and
// on a thread of its own: an X server that does not answer must not keep the emulator from ending.
void PutBackAtTheEnd() {
	if (!g_left_vrr.load(std::memory_order_relaxed)) return;
	const auto done = std::make_shared<std::promise<void>>();
	auto       back = done->get_future();
	std::thread([done] {
		{
			const std::lock_guard lock(g_hold_mutex);
			g_ends = true;
		}
		if (Root root = FindRoot(); root.conn != nullptr) {
			if (IsHeld(root.conn, root.root, root.enabled)) {
				AskVrr(root, true);
				(void)Ask(root); // (answered: X has the one before, too)
			}
			root.Close();
		}
		done->set_value();
	}).detach();
	if (back.wait_for(std::chrono::milliseconds(500)) != std::future_status::ready) {
		std::fprintf(stderr, "video out: the X server does not answer: VRR may stay off until the next start\n");
	}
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
		Hold       hold;
		if (has_state && PutLeftoverBack(root)) AwaitVrr(root, true); // (else the title would be told that there is none)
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
			if (has_state) {
				Rest(root, hold);
			} else {
				std::this_thread::sleep_for(std::chrono::seconds(1));
			}
		}
		g_left_vrr.store(false, std::memory_order_relaxed);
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
	const bool in_use = Mode() != 0 && (g_gamescope_says.load(std::memory_order_relaxed) ? InUseOnDisplay() || g_left_vrr.load(std::memory_order_relaxed) : Mode() == 1);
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
	if (pegged != g_pegged.load(std::memory_order_relaxed)) g_peg_changed.store(SteadyNs(), std::memory_order_relaxed);
	const bool news = g_pegged.exchange(pegged, std::memory_order_relaxed) != pegged;
#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
	if (news) Wake();
#endif
	if (news && said.load(std::memory_order_relaxed) < 200) {
		std::fprintf(stderr, "video out: the title %s the output %s a fixed rate%s\n", pegged ? "pegs" : "unpegs", pegged ? "to" : "from",
		             said.fetch_add(1, std::memory_order_relaxed) == 199 ? "; further changes are not logged" : "");
	}
}

void NoteVblankHz(uint32_t hz) {
	const bool news = g_vblank_hz.exchange(hz, std::memory_order_relaxed) != hz;
#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
	if (news) Wake();
#else
	(void)news;
#endif
}

void SetHeadset(bool on) {
	const bool news = g_headset.exchange(on, std::memory_order_relaxed) != on;
#if defined(KYTY_DIRECT_PRESENT) && KYTY_DIRECT_PRESENT
	if (news) Wake();
#else
	(void)news;
#endif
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
			// (of this process alone, not of one forked from it)
			static const pid_t emulator = getpid();
			constexpr auto     at_end   = [] {
				if (getpid() == emulator) PutBackAtTheEnd();
			};
			(void)std::atexit(at_end);
			(void)std::at_quick_exit(at_end);
			return;
		}
#endif
		if (RangeMatters()) LookAtScreens();
	});
}

} // namespace Libs::VideoOut::Vrr
