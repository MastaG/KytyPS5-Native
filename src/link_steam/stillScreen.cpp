#include "link_steam/stillScreen.h"

#include "link_steam/steamProgram.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <pthread.h>
#include <utility>
#include <vector>
#include <xcb/xcb.h>

namespace Libs::LinkSteam {

namespace {

constexpr auto     REDRAWS = std::chrono::microseconds(16667);
constexpr auto     LOOKS   = std::chrono::milliseconds(50);
constexpr uint32_t STEAM   = 769;                      // its own pages
constexpr uint32_t UNSEEN  = 0x00080000 | 0x00000020; // Windows' WS_EX_LAYERED and WS_EX_TRANSPARENT: by these gamescope knows a decoration (its is_same_app_override_decoration)

uint64_t NowUs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Freed {
	void operator()(void* p) const { std::free(p); }
};
template <typename T>
using Reply = std::unique_ptr<T, Freed>;

// One of gamescope's X servers.
class Server {
public:
	explicit Server(const char* name): m_x(xcb_connect(name, nullptr)) {
		if (xcb_connection_has_error(m_x) == 0) {
			m_screen = xcb_setup_roots_iterator(xcb_get_setup(m_x)).data;
		}
	}
	~Server() { xcb_disconnect(m_x); }
	Server(const Server&)            = delete;
	Server& operator=(const Server&) = delete;

	[[nodiscard]] bool         Is() const { return m_screen != nullptr && xcb_connection_has_error(m_x) == 0; }
	[[nodiscard]] xcb_window_t Root() const { return m_screen->root; }
	[[nodiscard]] uint32_t     Width() const { return m_screen->width_in_pixels; }

	[[nodiscard]] xcb_atom_t Atom(const char* name) const {
		const Reply<xcb_intern_atom_reply_t> r(xcb_intern_atom_reply(m_x, xcb_intern_atom(m_x, 0, static_cast<uint16_t>(std::strlen(name)), name), nullptr));
		return r != nullptr ? r->atom : xcb_atom_t {XCB_ATOM_NONE};
	}
	[[nodiscard]] std::vector<uint32_t> Values(xcb_window_t window, const char* name) const {
		const Reply<xcb_get_property_reply_t> r(xcb_get_property_reply(m_x, xcb_get_property(m_x, 0, window, Atom(name), XCB_ATOM_ANY, 0, 16), nullptr));
		if (r == nullptr || r->format != 32) {
			return {};
		}
		const auto* const from = static_cast<const uint32_t*>(xcb_get_property_value(r.get()));
		return {from, from + xcb_get_property_value_length(r.get()) / 4};
	}
	[[nodiscard]] std::optional<uint32_t> Value(xcb_window_t window, const char* name) const {
		const auto all = Values(window, name);
		return all.empty() ? std::nullopt : std::optional(all[0]);
	}
	// Steam's menu, or its other one: over the whole width and to be seen. (What is smaller is a notification.)
	[[nodiscard]] bool ShowsOverlay() const {
		const Reply<xcb_query_tree_reply_t> tree(xcb_query_tree_reply(m_x, xcb_query_tree(m_x, Root()), nullptr));
		if (tree == nullptr) {
			return false;
		}
		const auto* const windows = xcb_query_tree_children(tree.get());
		for (int i = 0; i < xcb_query_tree_children_length(tree.get()); i++) {
			if (Value(windows[i], "STEAM_OVERLAY").value_or(0) == 0 || Value(windows[i], "_NET_WM_WINDOW_OPACITY").value_or(UINT32_MAX) == 0) {
				continue;
			}
			const Reply<xcb_get_geometry_reply_t> size(xcb_get_geometry_reply(m_x, xcb_get_geometry(m_x, windows[i]), nullptr));
			if (size != nullptr && size->width >= Width()) {
				return true;
			}
		}
		return false;
	}

	xcb_connection_t* X() const { return m_x; }
	xcb_screen_t*     Screen() const { return m_screen; }

private:
	xcb_connection_t* m_x;
	xcb_screen_t*     m_screen = nullptr;
};

// The first of the session's servers, where gamescope says what is in front: that of DISPLAY, if it is one, else the one with the lowest number (a gamescope inside a game comes later).
std::unique_ptr<Server> FindFirst() {
	std::vector<std::string> names;
	if (const char* const own = std::getenv("DISPLAY"); own != nullptr) {
		names.emplace_back(own);
	}
	std::vector<int> numbers;
	std::error_code  error;
	for (std::filesystem::directory_iterator it("/tmp/.X11-unix", error), end; !error && it != end; it.increment(error)) {
		const auto file = it->path().filename().string();
		int        number = 0;
		if (file.size() > 1 && file[0] == 'X' && std::from_chars(file.data() + 1, file.data() + file.size(), number).ec == std::errc {}) {
			numbers.push_back(number);
		}
	}
	std::ranges::sort(numbers);
	for (const int number: numbers) {
		names.push_back(":" + std::to_string(number));
	}
	for (const auto& name: names) {
		auto server = std::make_unique<Server>(name.c_str());
		if (server->Is() && server->Value(server->Root(), "GAMESCOPE_XWAYLAND_SERVER_ID") == 0u) {
			return server;
		}
	}
	return nullptr;
}

struct Front {
	std::string display; // the server that it is on
	uint32_t    app = 0;

	bool operator==(const Front&) const = default;
};

// Whose window is in front: a game's, or Steam's own page.
std::optional<Front> InFront(const Server& first) {
	const auto name   = first.Values(first.Root(), "GAMESCOPE_FOCUS_DISPLAY");
	const auto window = first.Value(first.Root(), "GAMESCOPE_FOCUSED_WINDOW");
	if (name.empty() || window.value_or(0) == 0) {
		return std::nullopt;
	}
	std::array<char, 16 * sizeof(uint32_t) + 1> text {};
	std::memcpy(text.data(), name.data(), name.size() * sizeof(uint32_t));
	Front        front {.display = text.data()};
	const Server server(front.display.c_str());
	if (!server.Is()) {
		return std::nullopt;
	}
	front.app = server.Value(*window, "STEAM_GAME").value_or(*window); // (gamescope's own number for a window without one)
	return front;
}

class Decoration {
public:
	explicit Decoration(const Front& front): m_server(front.display.c_str()) {
		if (!m_server.Is()) {
			return;
		}
		auto* const x = m_server.X();
		for (auto depth = xcb_screen_allowed_depths_iterator(m_server.Screen()); depth.rem != 0 && m_visual == 0; xcb_depth_next(&depth)) {
			if (depth.data->depth == 32 && xcb_depth_visuals_length(depth.data) != 0) { // one with alpha
				m_visual = xcb_depth_visuals(depth.data)[0].visual_id;
			}
		}
		if (m_visual == 0) {
			return;
		}
		const auto colours = xcb_generate_id(x);
		m_window           = xcb_generate_id(x);
		m_brush            = xcb_generate_id(x);
		xcb_create_colormap(x, XCB_COLORMAP_ALLOC_NONE, colours, m_server.Root(), m_visual);
		const std::array<uint32_t, 4> values = {0, 0, 1, colours}; // clear, without a border, by no window manager's leave
		xcb_create_window(x, 32, m_window, m_server.Root(), 0, 0, 2, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, m_visual, XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_COLORMAP, values.data());
		xcb_create_gc(x, m_brush, m_window, 0, nullptr);
		Say("STEAM_GAME", front.app);
		Say("_NET_WM_WINDOW_OPACITY", 1); // of four thousand million
		xcb_map_window(x, m_window);
		Say("_WINE_HWND_EXSTYLE", UNSEEN); // (gamescope reads this one only when it changes on a window that it knows)
		xcb_flush(x);
	}
	[[nodiscard]] bool Is() const { return m_window != 0 && xcb_connection_has_error(m_server.X()) == 0; }
	void               Redraw() {
        const uint32_t        colour = (m_odd = !m_odd) ? 0x01000000 : 0;
        const xcb_rectangle_t all {0, 0, 2, 1};
        xcb_change_gc(m_server.X(), m_brush, XCB_GC_FOREGROUND, &colour);
        xcb_poly_fill_rectangle(m_server.X(), m_window, m_brush, 1, &all);
        xcb_flush(m_server.X());
	}

private:
	void Say(const char* name, uint32_t value) const {
		xcb_change_property(m_server.X(), XCB_PROP_MODE_REPLACE, m_window, m_server.Atom(name), XCB_ATOM_CARDINAL, 32, 1, &value);
	}

	Server         m_server; // with its connection the window goes
	xcb_visualid_t m_visual = 0;
	xcb_window_t   m_window = 0;
	xcb_gcontext_t m_brush  = 0;
	bool           m_odd    = false;
};

} // namespace

bool IsSteamInFront() {
	const auto first = FindFirst();
	const auto front = first != nullptr ? InFront(*first) : std::nullopt;
	return front && front->app == STEAM;
}

bool StillScreen::NeedsMenu(std::string_view gamescope) {
	constexpr std::string_view BEFORE = "gamescope version ";
	const auto                 at     = gamescope.find(BEFORE);
	if (at == std::string_view::npos) {
		return false;
	}
	std::array<int, 3> number {};
	const char *       from = gamescope.data() + at + BEFORE.size(), *const end = gamescope.data() + gamescope.size();
	for (size_t i = 0; i < number.size(); i++) {
		const auto read = std::from_chars(from, end, number[i]);
		if (read.ec != std::errc {} || (i + 1 < number.size() && (read.ptr == end || *read.ptr != '.'))) {
			return false;
		}
		from = read.ptr + 1;
	}
	return number < std::array {3, 17, 2};
}

void StillScreen::Begin(const std::string& gamescope) {
	End();
	Owe();
	m_over   = false;
	m_thread = std::thread([this, menu = NeedsMenu(gamescope)] { Main(menu); });
}

void StillScreen::End() {
	m_over = true;
	if (m_thread.joinable()) {
		m_thread.join();
	}
}

void StillScreen::Owe() {
	m_owed_at = NowUs();
}

void StillScreen::Picture(uint64_t at_us) {
	m_picture_at = at_us;
	m_owed_at    = 0;
}

void StillScreen::Main(bool menu) {
	(void)pthread_setname_np(pthread_self(), "KytyLinkStill");
	const auto is_owed = [this] {
		const uint64_t since = m_owed_at;
		return since != 0 && NowUs() > since + OWED_US;
	};
	while (m_redraw && !m_over) {
		if (is_owed()) {
			m_redraw();
		}
		std::this_thread::sleep_for(REDRAWS);
	}
	const auto first = m_over ? nullptr : FindFirst();
	if (first == nullptr && !m_over) {
		std::fprintf(stderr, "KytyLink: Steam: no X server of gamescope's was found: a screen that stands still may not appear, nor its menu\n");
	}
	std::unique_ptr<Decoration> window;
	Front                       of;
	auto                        looked = std::chrono::steady_clock::time_point {};
	while (!m_over && first != nullptr && first->Is()) {
		const auto now  = std::chrono::steady_clock::now();
		const bool owed = is_owed();
		if (now >= looked + LOOKS && (window != nullptr || owed || (menu && NowUs() > m_picture_at + STILL_US))) {
			looked = now;
			// (Steam's own pages are in front with their menu, whose changes count there; and they stand still most of the time, so this is one question.)
			const auto over  = [&] { return menu && first->Value(first->Root(), "GAMESCOPE_FOCUSED_APP") != STEAM && first->ShowsOverlay(); };
			const auto front = owed || over() ? InFront(*first) : std::nullopt;
			if (window != nullptr && (!front || *front != of || !window->Is())) {
				window.reset();
			}
			if (window == nullptr && front) {
				of     = *front;
				window = std::make_unique<Decoration>(of);
			}
			m_there = window != nullptr;
		}
		if (window != nullptr) {
			window->Redraw();
		}
		std::this_thread::sleep_for(window != nullptr ? std::chrono::duration_cast<std::chrono::microseconds>(REDRAWS) : std::chrono::duration_cast<std::chrono::microseconds>(LOOKS));
	}
	m_there = false;
}

} // namespace Libs::LinkSteam
