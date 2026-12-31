// What gamescope says on its root window, and what becomes of it (graphics/presentation/vrr.cpp): its frame limit, the display's rate, VRR. The X server is the
// test's own: it holds the window's properties and answers for one as X does, with nothing where it is of another type than the one asked for.
#define KYTY_DIRECT_PRESENT 1
#include "graphics/presentation/vrr.cpp"

#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
struct Property {
	xcb_atom_t            type   = XCB_ATOM_CARDINAL;
	uint8_t               format = 32;
	std::vector<uint32_t> values;
};
std::map<std::string, Property> g_window; // the root window's properties
std::vector<std::string>        g_names;  // of the atoms, from 1000 on
constexpr xcb_atom_t            kFirstAtom = 1000;
int                             g_failed   = 0;

#define CHECK(x)                                                                                                                                                  \
	do {                                                                                                                                                          \
		if (!(x)) g_failed++, std::printf("VideoOutGamescopeTests.cpp:%d: failed: %s\n", __LINE__, #x);                                                           \
	} while (false)
} // namespace

extern "C" {
xcb_connection_t* xcb_connect(const char*, int*) { return reinterpret_cast<xcb_connection_t*>(&g_window); }
int               xcb_connection_has_error(xcb_connection_t*) { return 0; }
void              xcb_disconnect(xcb_connection_t*) {}
const xcb_setup_t* xcb_get_setup(xcb_connection_t*) { return nullptr; }
xcb_screen_iterator_t xcb_setup_roots_iterator(const xcb_setup_t*) {
	static xcb_screen_t screen {};
	return {.data = &screen, .rem = 1, .index = 0};
}
xcb_intern_atom_cookie_t xcb_intern_atom(xcb_connection_t*, uint8_t, uint16_t length, const char* name) {
	g_names.emplace_back(name, length);
	return {static_cast<unsigned>(g_names.size() - 1)};
}
xcb_intern_atom_reply_t* xcb_intern_atom_reply(xcb_connection_t*, xcb_intern_atom_cookie_t cookie, xcb_generic_error_t**) {
	auto* reply = static_cast<xcb_intern_atom_reply_t*>(std::calloc(1, sizeof(xcb_intern_atom_reply_t)));
	reply->atom = kFirstAtom + cookie.sequence;
	return reply;
}
xcb_get_property_cookie_t xcb_get_property(xcb_connection_t*, uint8_t, xcb_window_t, xcb_atom_t property, xcb_atom_t type, uint32_t, uint32_t length) {
	CHECK(type == XCB_ATOM_CARDINAL && length == 1);
	return {property - kFirstAtom};
}
// (The values lie behind the reply, as xcb has them.)
xcb_get_property_reply_t* xcb_get_property_reply(xcb_connection_t*, xcb_get_property_cookie_t cookie, xcb_generic_error_t**) {
	auto*      reply = static_cast<xcb_get_property_reply_t*>(std::calloc(1, sizeof(xcb_get_property_reply_t) + sizeof(uint32_t)));
	const auto it    = g_window.find(g_names.at(cookie.sequence));
	if (it == g_window.end()) return reply;
	const Property& p = it->second;
	reply->type       = p.type;
	reply->format     = p.format;
	if (p.type != XCB_ATOM_CARDINAL || p.values.empty()) return reply; // (its type and format alone)
	reply->value_len = 1;
	std::memcpy(reply + 1, p.values.data(), sizeof(uint32_t));
	return reply;
}
void* xcb_get_property_value(const xcb_get_property_reply_t* reply) { return const_cast<xcb_get_property_reply_t*>(reply + 1); }
int   xcb_get_property_value_length(const xcb_get_property_reply_t* reply) { return static_cast<int>(reply->value_len * (reply->format / 8)); }
}

namespace {
using namespace Libs::VideoOut;

constexpr const char* kLimit = "GAMESCOPE_FPS_LIMIT";

void Is(const char* name, std::optional<uint32_t> value) {
	if (value) {
		g_window[name] = {.values = {*value}};
	} else {
		g_window.erase(name);
	}
}
// The pictures a second that are counted with, after another look at the window.
double Hz(const Vrr::Root& root, std::optional<uint32_t> limit, uint32_t display_hz = 120, bool vrr = true) {
	Is(kLimit, limit);
	Is("GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK", display_hz);
	Is("GAMESCOPE_VRR_FEEDBACK", vrr ? 1 : 0);
	(void)Vrr::Take(Vrr::Ask(root));
	CHECK(Vrr::DisplayHz() == display_hz && Vrr::InUseOnDisplay() == vrr); // (the title is told the display's rate, whatever the limit)
	return Vrr::PictureHz();
}

// `by_display`: KYTY_DISPLAY_PACE is not set, else 0.
void TheLimit(bool by_display) {
	Vrr::Root root;
	CHECK(root.Connect(":0") && !root.HasState());
	CHECK(Vrr::ByDisplay() == by_display);
	for (const bool vrr: {true, false}) {
		CHECK(Hz(root, {}, 120, vrr) == 120);
		CHECK(Hz(root, 0, 120, vrr) == 120);
		CHECK(Hz(root, 30, 120, vrr) == (by_display ? 30 : 120));
		CHECK(Hz(root, 60, 120, vrr) == (by_display ? 60 : 120));
		CHECK(Hz(root, 120, 120, vrr) == 120);
		CHECK(Hz(root, 144, 120, vrr) == 120 && Hz(root, 0xffffffffu, 120, vrr) == 120 && Hz(root, 0x80000000u, 120, vrr) == 120); // (more than there is, or a negative one)
	}
	CHECK(Hz(root, 60, 144, false) == (by_display ? 72 : 144)); // (every second refresh)
	CHECK(root.HasState());

	// Not a number at all: a text, none of 32 bits, an empty one. The limit that was there is over.
	for (const Property& nonsense: {Property {.type = XCB_ATOM_STRING, .format = 8, .values = {60}}, {.format = 8, .values = {60}}, {.format = 16, .values = {60}}, {.values = {}}}) {
		(void)Hz(root, 60);
		g_window[kLimit] = nonsense;
		CHECK(Vrr::Take(Vrr::Ask(root)) && Vrr::PictureHz() == 120);
	}
	// It is news once, and when it goes.
	(void)Hz(root, {});
	Is(kLimit, 60);
	CHECK(Vrr::Take(Vrr::Ask(root)) && !Vrr::Take(Vrr::Ask(root)));
	Is(kLimit, {});
	CHECK(Vrr::Take(Vrr::Ask(root)) && !Vrr::Take(Vrr::Ask(root)));
	// An app that is shown the title, too: the lower one of the two counts, also when gamescope's does not, and none when it has gone.
	(void)Hz(root, 60);
	for (const auto& [app, is]: {std::pair {30u, 30}, {60u, 60}, {90u, by_display ? 60 : 90}, {280u, by_display ? 60 : 120}, {0u, by_display ? 60 : 120}}) {
		Vrr::g_app_hz = app;
		CHECK(Vrr::PictureHz() == is && Vrr::DisplayHz() == 120);
	}
	// The display is not known, then neither is this.
	CHECK(Hz(root, 60, 0) == 0);

	// Without a limit VRR is timed as it was before there was one to know: by the display's own rate, to the last bit.
	for (uint32_t display_hz = 0; display_hz <= 360; display_hz++) {
		const auto   timing = Vrr::MakeTiming(60, Hz(root, {}, display_hz));
		const double former = display_hz != 0 ? 1.0 / static_cast<double>(display_hz) : 0.0;
		CHECK(timing.min_frame == former);
	}
}

// What a title is told of VRR (KYTY_VRR_TELL_TITLE, KYTY_VRR): in use on the display, whatever the title pegs; nothing without the switch.
void WhatIsTold(const char* tell, const char* mode) {
	Vrr::Root root;
	CHECK(root.Connect(":0"));
	const bool tells = tell != nullptr && tell[0] == '1';
	CHECK(Vrr::TellsTitle() == tells);
	for (const bool in_use: {false, true, false, true}) {
		(void)Hz(root, {}, 120, in_use);
		const bool timed = mode == nullptr ? in_use : mode[0] == '1';
		for (const bool pegged: {false, true, false}) {
			Vrr::SetPegged(pegged);
			CHECK(Vrr::Active() == (timed && !pegged));
			CHECK(Vrr::TitleSees() == (tells && timed));
		}
	}
	CHECK((Vrr::RangeFor(true, false) == Vrr::TitleRange {48, 60, 60}) && (Vrr::RangeFor(true, true) == Vrr::TitleRange {48, 120, 120}));
	CHECK((Vrr::RangeFor(false, true) == Vrr::TitleRange {0, 0, 0}));
}
int ToldInAnother(const char* tell, const char* mode) {
	const pid_t child = fork();
	if (child == 0) {
		tell != nullptr ? setenv("KYTY_VRR_TELL_TITLE", tell, 1) : unsetenv("KYTY_VRR_TELL_TITLE");
		mode != nullptr ? setenv("KYTY_VRR", mode, 1) : unsetenv("KYTY_VRR");
		WhatIsTold(tell, mode);
		std::fflush(stdout);
		_exit(g_failed != 0 ? 1 : 0);
	}
	int status = 1;
	return waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int InAnother(const char* value) { // the switch is read once a process
	const pid_t child = fork();
	if (child == 0) {
		if (value != nullptr) {
			setenv("KYTY_DISPLAY_PACE", value, 1);
		} else {
			unsetenv("KYTY_DISPLAY_PACE");
		}
		TheLimit(value == nullptr || value[0] != '0');
		std::fflush(stdout);
		_exit(g_failed != 0 ? 1 : 0);
	}
	int status = 1;
	return waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
} // namespace

int main() {
	CHECK(Vrr::ByDisplayFrom(nullptr) && Vrr::ByDisplayFrom("") && Vrr::ByDisplayFrom("1") && !Vrr::ByDisplayFrom("0"));
	for (const char* value: {static_cast<const char*>(nullptr), "", "1", "0"}) CHECK(InAnother(value) == 0);
	for (const char* tell: {static_cast<const char*>(nullptr), "", "0", "1"}) {
		for (const char* mode: {static_cast<const char*>(nullptr), "0", "1"}) CHECK(ToldInAnother(tell, mode) == 0);
	}
	if (g_failed == 0) std::puts("VideoOutGamescopeTests: ok");
	return g_failed == 0 ? 0 : 1;
}
