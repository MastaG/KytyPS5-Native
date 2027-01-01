// Kyty's menu and the headset's controllers: it has them for exactly as long as it is open, from the moment it opens, whoever opens it. And its rows of VR:
// "VR headset", "KytyLink" with its devices, and the controllers' that are not plugged in here. The real gameMenu.cpp;
// what the test does not reach is left without a definition (nativeGpu.cmake).
//   menu_headset_tests [folder]   also writes pictures of KytyLink's pages and of the code on the TV there (BMP)
#include "graphics/presentation/gameMenu.cpp"

#include "MenuPicture.h"
#include "libs/farPad.h"

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <unistd.h>

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("MenuHeadsetTests.cpp:%d: failed: %s\n", __LINE__, #x);                                        \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static uint32_t g_held_by = 0;
static int      g_calls   = 0;

namespace Libs::Controller {
void HoldHeadsetPads(uint32_t who, bool on) {
	g_held_by = on ? g_held_by | who : g_held_by & ~who;
	g_calls++;
}
static bool g_used_last = false;
bool        HeadsetPadsUsedLast() { return g_used_last; }
namespace PadProfiles {
static std::string g_title;
const std::string& Title() { return g_title; }
std::string        PadKind(int id) { return id == 7 ? "headset-touch_controller" : "dualsense"; }
bool               IsHeadset(std::string_view kind) { return kind.starts_with("headset"); }
static int         g_grip = -1, g_shipped_grip = -1, g_angle = -1;
int                StrengthPercentIn(int, Strength s, bool title) { return !title && s == Strength::Grip ? g_grip : !title && s == Strength::HandAngle ? g_angle : -1; }
int                ShippedStrength(int, Strength s) { return s == Strength::Grip ? g_shipped_grip : -1; }
int                StrengthPercent(int id, Strength s) { return StrengthPercentIn(id, s, false); }
bool               HasMapping(int) { return false; }
std::string        KindLabel(std::string_view) { return "Touch controllers"; }
} // namespace PadProfiles
// One of this machine, one of an app's, and a headset's controllers.
static bool               g_sense = false;
static std::map<int, int> g_player {{5, 0}, {6, -1}, {7, 1}};
static std::map<int, std::string> g_name {{5, "Here"}, {6, "There"}};
int                       PadList(PadEntry* out, int) {
    out[0] = {.id = 5, .player = g_player[5], .pinned = false, .way = PadEntry::Way::Wireless, .battery = 30, .name = {}};
    out[1] = {.id = 6, .player = g_player[6], .pinned = false, .way = PadEntry::Way::App, .battery = 80, .name = {}};
    for (int i: {0, 1}) std::snprintf(out[i].name, sizeof(out[i].name), "%s", g_name[out[i].id].c_str());
    out[2] = {.id = 7, .player = g_player[7], .pinned = false, .way = PadEntry::Way::Headset, .battery = -1, .name = "VR controllers"};
    return 3;
}
static int  g_keyboard = 0;
static bool g_apps     = false;
bool        PlayerOneIsApps() { return g_apps; }
int  KeyboardPlayerSetting() { return g_keyboard; }
bool HasPlayerJoined(int player) { return player < 2; }
bool IsPlayerConnected(int) { return true; }
static bool g_joins = true;
bool PadsJoin() { return g_joins; }
static int  g_steams = 0; // the pad that Steam made
bool        PadIsSteams(int id) { return id == g_steams; }
static MenuButtons g_there {"View + Menu", "Xbox button"};
MenuButtons PadMenuButtons(int id) { return id == 7 ? MenuButtons {"Menu + View", ""} : id == 6 ? g_there : MenuButtons {}; }
bool PadVrPortsOpen() { return g_sense; }
void PadUsed(int) {}
int  PadPlayer(int id) { return g_player[id]; }
static int g_watches = 0; // the pad of somebody who only watches, until it joins
bool       PadWatches(int id) { return id == g_watches && g_player[id] < 0; }
int  NextPlayer() { return 1; }
bool PadJoin(int id, int player) {
	for (auto& [other, has]: g_player) has = has == player ? -1 : has;
	g_player[id] = player;
	return true;
}
float GetSettingScale(Setting) { return 1.0f; }
} // namespace Libs::Controller

static std::vector<Libs::Link::LinkedDevice> g_devices;
static std::string                           g_unpaired;
static Libs::Link::NewDevices                g_new;
static int                                   g_turned_away = 0;
namespace Libs::Link {
std::vector<LinkedDevice> LinkedDevices() { return g_devices; }
void                      Unpair(const std::string& id) {
    g_unpaired = id;
    std::erase_if(g_devices, [&id](const auto& d) { return d.id == id; });
}
NewDevices GetNewDevices() { return g_new; }
void       LetAsk(bool on) { g_new.may = on ? NewDevices::May::Allowed : NewDevices::May::Blocked; }
void       TurnAway() { g_turned_away++; }
} // namespace Libs::Link
static std::string g_message;
namespace Libs::Graphics {
int RestartExitCode() { return 0; }
namespace DeckyBundle {
bool Available() { return false; }
} // namespace DeckyBundle
void NotifySystemMessage(std::string_view title, std::string_view text) { g_message = std::string(title) + "|" + std::string(text); }
void NotifyOutsideMenu(std::string_view title, std::string_view text) { NotifySystemMessage(title, text); }
} // namespace Libs::Graphics

static bool                 g_uses_one = false;
static bool                 g_supports = false;
static bool                 g_plugged  = true;
static bool                 g_may_come = false; // a headset, from somewhere
static std::string          g_headset;          // the name of the one that is there
static Libs::Vr::LinkStatus g_link;
namespace Loader {
namespace GraphicsSettings {
MenuSnapshot Snapshot() { return {}; }
} // namespace GraphicsSettings
namespace PadGlyphs {
bool TitleSupported() { return false; }
} // namespace PadGlyphs
bool TitleUsesHeadset() { return g_uses_one; }
bool TitleSupportsVr() { return g_supports; }
} // namespace Loader
namespace Libs::Vr {
LinkStatus GetLinkStatus() { return g_link; }
void       SwitchHeadset(bool on) { g_plugged = on; }
bool       HeadsetSwitchedOn() { return g_plugged; }
bool       HeadsetMayCome() { return g_may_come; }
std::string HeadsetName() { return g_headset; }
static VrControllerInput g_right;
VrControllerInput ReadController(int hand) {
	VrControllerInput in = hand == 1 ? g_right : VrControllerInput {};
	in.connected         = hand == 1;
	return in;
}
} // namespace Libs::Vr

namespace Libs::Graphics {
static void Menu() {
	// The one dialog that opens by itself (FallbackNoticeTick), with no event before or after it.
	SetState({Page::FallbackAsk});
	CHECK(GameMenuOpen() && g_held_by == 1u && g_calls == 1);
	SetState({Page::Main}); // from page to page: nobody lets go in between
	SetState({Page::Settings});
	CHECK(g_held_by == 1u && g_calls == 1);
	SetState({});
	CHECK(!GameMenuOpen() && g_held_by == 0u && g_calls == 2);
	SetState({Page::Main}); // the player
	CHECK(g_held_by == 1u);
	SetState({});
	SetState({});
	CHECK(g_held_by == 0u && g_calls == 4);
}

static V2Row Row(void (*rows)(V2Page&)) {
	V2Page p;
	rows(p);
	CHECK(p.rows.size() <= 1);
	return p.rows.empty() ? V2Row {} : std::move(p.rows[0]);
}

static void VrHeadsetRow() {
	const auto root = std::filesystem::temp_directory_path() / ("kyty-menuheadset-" + std::to_string(::getpid()));
	const auto path = root / "vr" / "PPSA00001";
	std::filesystem::create_directories(root / "menu");
	std::filesystem::create_directories(root / "vr");
	setenv("KYTY_MENU_SETTINGS", (root / "menu" / "PPSA00001").c_str(), 1);
	const auto write = [&](const char* word) { std::ofstream(path) << word << "\n"; };
	const auto file  = [&] {
		std::ifstream in(path);
		std::string   word;
		in >> word;
		return word;
	};
	// A start, as the run script and the emulator make it.
	const auto start = [](const char* setting, bool vr, bool may_come = false, const char* launcher = nullptr) {
		g_may_come = may_come;
		launcher != nullptr ? setenv("KYTY_VR_LAUNCHER", launcher, 1) : unsetenv("KYTY_VR_LAUNCHER");
		setting != nullptr ? setenv("KYTY_VR_SETTING", setting, 1) : unsetenv("KYTY_VR_SETTING");
		Config::ConfigOptions options;
		options.vr_enabled = vr;
		Config::Load(options);
		g_plugged = true;
	};
	const auto says = [](const V2Row& r, const char* text) { return r.desc.find(text) != std::string::npos; };

	start(nullptr, false);
	CHECK(Row(V2VrHeadsetRow).label.empty()); // a game that knows no headset
	const auto waits = [&path] { return VrState(path).waits; }; // (what Restart game counts)
	CHECK(!waits());

	// It supports VR, nothing is set, and there is nothing that a headset could come from.
	g_uses_one = g_supports = true;
	auto r                  = Row(V2VrHeadsetRow);
	CHECK(r.label == "VR headset" && r.value == "Automatic" && r.can_left && !r.can_right && !r.next);
	CHECK(r.desc == "No headset" && !waits());
	r.step(-1);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && r.can_right && !r.can_left && !r.next && file() == "off" && r.desc == "No headset" && !waits());
	CHECK(g_plugged); // (nothing to unplug in this start)

	// The next start with it.
	start("off", false);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && r.desc == "No headset" && !waits());

	// Started with Off, and a headset could come: from the next start.
	start("off", false, true);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && r.desc == "No headset");
	r.activate();
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Automatic" && r.next && file() == "automatic" && waits());

	// The restart that takes it: out and in again while the game runs.
	for (const char* setting: {"automatic", static_cast<const char*>(nullptr)}) {
		setting != nullptr ? write("on") : static_cast<void>(std::filesystem::remove(path)); // ("on": what it was called before)
		start(setting, true, true);
		r = Row(V2VrHeadsetRow);
		CHECK(r.value == "Automatic" && r.can_left && !r.next && r.desc == "No headset" && !waits());
		g_headset = "Steam Frame"; // it comes
		r         = Row(V2VrHeadsetRow);
		CHECK(r.value == "Automatic" && r.desc == "Steam Frame");
		g_headset.clear();
		r.step(-1);
		r = Row(V2VrHeadsetRow);
		CHECK(!g_plugged && file() == "off" && r.value == "Off" && r.can_right && !r.next && !says(r, "next start") && !waits());
		r.step(1);
		CHECK(g_plugged && file() == "automatic" && Row(V2VrHeadsetRow).value == "Automatic" && !waits());
		r.activate(); // (of the row as it was drawn: on Off)
		CHECK(g_plugged);
		Row(V2VrHeadsetRow).activate();
		CHECK(!g_plugged && file() == "off");
		Row(V2VrHeadsetRow).reset();
		CHECK(g_plugged && file() == "automatic");
	}
	write("off"); // in Decky, meanwhile
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Automatic" && !r.next && says(r, "From the next start: Off.") && waits());

	// --vr in the launcher's arguments: Off is for this run.
	for (const char* setting: {"automatic", "off", static_cast<const char*>(nullptr)}) {
		start(setting, true, true, "1");
		CHECK(Row(V2VrHeadsetRow).value == "Automatic" && !says(Row(V2VrHeadsetRow), "From the next start") && !waits());
		Row(V2VrHeadsetRow).step(-1);
		r = Row(V2VrHeadsetRow);
		CHECK(!g_plugged && r.value == "Off" && says(r, "From the next start: Automatic.") && waits());
	}

	// Started by hand, without the run script's files: it unplugs all the same.
	unsetenv("KYTY_MENU_SETTINGS");
	start(nullptr, true, true);
	Row(V2VrHeadsetRow).step(-1);
	CHECK(!g_plugged && Row(V2VrHeadsetRow).value == "Off" && file() == "off");
	start(nullptr, false);
	CHECK(Row(V2VrHeadsetRow).label.empty());
	setenv("KYTY_MENU_SETTINGS", (root / "menu" / "PPSA00001").c_str(), 1);

	// The headset's library in a module of the game only: Off until it is chosen.
	std::filesystem::remove(path);
	g_supports = false;
	start(nullptr, false, true);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && !waits());
	r.step(1);
	CHECK(Row(V2VrHeadsetRow).value == "Automatic" && Row(V2VrHeadsetRow).next && waits());
	std::filesystem::remove(path);
	g_uses_one = false;
	CHECK(Row(V2VrHeadsetRow).label.empty());
	write("off");
	CHECK(Row(V2VrHeadsetRow).label == "VR headset"); // set once: the row stays
	std::filesystem::remove_all(root);
}

// The tab has one row for it, not a second one to unplug.
static void ConsoleTab() {
	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	unsetenv("KYTY_MENU_SETTINGS");
	V2Page p;
	V2ConsoleRows(p);
	const auto named = [&p](const char* label) { return std::count_if(p.rows.begin(), p.rows.end(), [label](const V2Row& r) { return r.label == label; }); };
	CHECK(p.rows.size() > 2 && p.rows[0].heading && p.rows[0].label == "This game" && p.rows[1].label == "VR headset");
	CHECK(named("VR headset") == 1 && named("Headset connected") == 0 && named("TV sound in VR") == 1);
	Config::Load({});
	p = {};
	V2ConsoleRows(p);
	CHECK(named("VR headset") == 0 && named("This game") == 0 && named("TV sound in VR") == 0 && named("TV sound") == 0);
	g_link = {Vr::LinkStatus::Kind::Ready, {}}; // KytyLink, in a title without VR
	p      = {};
	V2ConsoleRows(p);
	g_link = {};
	CHECK(named("TV sound") == 1 && named("TV sound in VR") == 0 && named("KytyLink") == 1 && named("VR headset") == 0);
}

static void KytyLinkRow() {
	using Kind = Vr::LinkStatus::Kind;
	CHECK(Row(V2KytyLinkRow).label.empty()); // not meant to be open: nothing of it is seen
	g_link = {Kind::Ready, {}};
	auto r = Row(V2KytyLinkRow);
	CHECK(r.label == "KytyLink" && r.value == "Ready" && r.enabled);
	CHECK(!r.can_left && !r.can_right && !r.step && !r.activate && !r.reset); // no switch
	g_link = {Kind::Connected, "Steam Frame"};
	CHECK(Row(V2KytyLinkRow).value == "Connected: Steam Frame");
	g_link = {Kind::Connected, ""}; // (an app that gives no name)
	CHECK(Row(V2KytyLinkRow).value == "Connected");
	g_link = {Kind::NotRunning, "port 5290: Address already in use"};
	r      = Row(V2KytyLinkRow);
	CHECK(r.value == "Not running" && !r.enabled && r.desc == "port 5290: Address already in use");
	// Which version it is, after what there is to say.
	g_link = {Kind::NotRunning, "No PyroWave", "1.2.3"};
	r      = Row(V2KytyLinkRow);
	CHECK(r.label == "KytyLink" && r.value == "Not running" && r.desc == "No PyroWave. Version 1.2.3");
	g_link = {Kind::Ready, {}, "1.2.3"};
	CHECK(Row(V2KytyLinkRow).value == "Ready" && Row(V2KytyLinkRow).desc == "Waiting for the app. Version 1.2.3");
	g_link = {Kind::Connected, "Deck", "1.2.3"};
	CHECK(Row(V2KytyLinkRow).value == "Connected: Deck" && Row(V2KytyLinkRow).desc == "Version 1.2.3");
	g_link = {Kind::Connected, "Deck"}; // the headset app before it
	CHECK(Row(V2KytyLinkRow).desc.empty());
}

// Who may connect: from KytyLink's row, with one question before one is unpaired.
static void LinkedDevicesPage() {
	using Kind = Vr::LinkStatus::Kind;
	setenv("KYTY_KYTYLINK", "1", 1);
	g_link = {Kind::Ready, {}};
	auto r = Row(V2KytyLinkRow);
	CHECK(r.submenu && r.activate);
	r.activate();
	CHECK(GetState().page == Page::LinkedDevices);
	const auto page = [] {
		V2Page p;
		V2LinkedDeviceRows(p);
		CHECK(p.title == "Linked devices" && !p.rows.empty() && p.rows[0].label == "New devices");
		return p;
	};
	auto p = page();
	CHECK(p.rows.size() == 1 && p.status == std::vector<std::string> {"No devices"});
	g_devices = {{.id = "", .name = "PC", .connected = true, .days = 0}, {.id = "aa", .name = "Steam Frame", .days = 3}, {.id = "bb", .name = "", .days = -1}};
	g_new.secret = true;
	p            = page();
	CHECK(p.rows.size() == 4 && p.status == std::vector<std::string> {"Secret file in use"});
	CHECK(p.rows[1].label == "PC" && p.rows[1].value == "Connected" && !p.rows[1].activate); // (nothing to unpair)
	CHECK(p.rows[2].label == "Steam Frame" && p.rows[2].value == "3 days ago" && p.rows[3].label == "No name" && p.rows[3].value == "-"); // (not known when)
	p.rows[2].activate();
	CHECK(GetState().page == Page::UnpairAsk && GetState().device == "aa" && g_unpaired.empty());
	p = {};
	V2UnpairAsk(p, GetState().device);
	CHECK(p.title == "Unpair?" && p.header.size() == 1 && p.header[0] == "Steam Frame" && p.prompts.size() == 2);
	V2Back(GetState());
	CHECK(GetState().page == Page::LinkedDevices && g_unpaired.empty());
	p.on_accept();
	CHECK(GetState().page == Page::LinkedDevices && g_unpaired == "aa" && g_devices.size() == 2 && g_message.empty());
	g_new.unsaved = true; // that is said for as long as it is so
	CHECK((page().status == std::vector<std::string> {"Unpair not saved", "Secret file in use"}));
	SetState({});
	g_link    = {};
	g_new     = {};
	g_devices = {};
	unsetenv("KYTY_KYTYLINK");
	using Libs::Link::SeenText;
	CHECK(SeenText({.days = 0}) == "Today" && SeenText({.days = 1}) == "Yesterday" && SeenText({.days = 2}) == "2 days ago" && SeenText({.connected = true, .days = 2}) == "Connected");
}

// Whether new devices may ask, and the player can turn one away.
static void NewDevicesRow() {
	using May      = Libs::Link::NewDevices::May;
	const auto row = [](size_t i = 0) {
		V2Page p;
		V2LinkedDeviceRows(p);
		CHECK(p.rows.size() > i);
		return p.rows[i];
	};
	CHECK(row().value == "Blocked" && row().can_right && row().can_left && row().enabled);
	row().activate();
	CHECK(g_new.may == May::Allowed && row().value == "Allowed" && row().can_left && row().can_right);
	row().activate();
	CHECK(g_new.may == May::Blocked);
	for (const int d: {1, 1, -1, -1}) { // either way it is the other one
		const auto before = g_new.may;
		row().step(d);
		CHECK(g_new.may != before);
	}
	g_new.may = May::Full;
	CHECK(row().value == "List full" && !row().enabled && !row().activate);

	g_new = {.may = May::Allowed, .code = "123456", .device = "Phone"};
	CHECK(row(1).label == "Turn away" && row(1).value == "Phone" && g_turned_away == 0);
	// The code comes while the player is about to unpair a device: Cross still means that one, and nobody is turned away by it.
	g_devices                = {{.id = "aa", .name = "One", .days = 1}, {.id = "bb", .name = "Two", .days = 2}};
	Libs::Link::g_code_shown = true;
	g_new.code.clear();
	for (int focus: {1, 2}) {
		SetState({Page::LinkedDevices, focus});
		g_new.code = "123456";
		CHECK(V2Navigate(0, 0, true, false) && GetState().page == Page::UnpairAsk && GetState().device == (focus == 1 ? "aa" : "bb") && g_turned_away == 0);
		g_new.code.clear();
	}
	// It is the last one, one press up from the first, and asks. No: the list again.
	g_new.code = "123456";
	SetState({Page::LinkedDevices});
	CHECK(V2Navigate(-1, 0, false, false) && GetState().selected == 3);
	CHECK(V2Navigate(0, 0, true, false) && GetState().page == Page::TurnAwayAsk && g_turned_away == 0);
	CHECK(std::string_view(V2Build(GetState()).back) == "Cancel");
	CHECK(V2Navigate(0, 0, false, true) && GetState().page == Page::LinkedDevices && g_turned_away == 0);
	(void)V2Navigate(-1, 0, false, false);
	(void)V2Navigate(0, 0, true, false);
	CHECK(V2Navigate(0, 0, true, false) && GetState().page == Page::LinkedDevices && g_turned_away == 1);
	(void)V2Navigate(-1, 0, false, false);
	(void)V2Navigate(0, 0, true, false);
	Libs::Link::g_code_shown = false; // the code goes while it asks
	TurnAwayTick();
	CHECK(GetState().page == Page::LinkedDevices);
	SetState({});
	g_devices = {};

	// While the menu is closed the button that opens it asks that first (that button's way here: link_host_tests).
	CHECK(V2FirstPage().page == Page::Main);
	Libs::Link::g_code_shown = true;
	SetState(V2FirstPage());
	CHECK(GetState().page == Page::TurnAwayAsk);
	V2Page p = V2Build(GetState());
	CHECK(p.title == "Turn away?" && p.header == std::vector<std::string> {"Phone"} && p.card && p.rows.size() == 2 && p.rows[0].label == "Turn away" && p.rows[1].label == "Block new devices" && std::string_view(p.back) == "Menu");
	CHECK(V2Navigate(0, 0, false, true) && GetState().page == Page::Main && g_turned_away == 1);
	SetState(V2FirstPage());
	CHECK(V2Navigate(0, 0, true, false) && GetState().page == Page::Closed && g_turned_away == 2 && g_new.may == May::Allowed);
	for (const bool from_list: {false, true}) { // the second choice
		g_new.may = May::Allowed;
		SetState(V2FirstPage());
		if (from_list) {
			MenuState s {Page::TurnAwayAsk};
			s.from_list = true;
			SetState(s);
		}
		CHECK(V2Navigate(0, 1, false, false) && GetState().selected == 1 && g_turned_away == 2 && g_new.may == May::Allowed);
		CHECK(V2Navigate(0, 0, true, false) && GetState().page == (from_list ? Page::LinkedDevices : Page::Closed) && g_turned_away == 3 && g_new.may == May::Blocked);
		g_turned_away = 2;
	}
	g_new.may = May::Allowed;
	SetState(V2FirstPage());
	TurnAwayTick();
	CHECK(GetState().page == Page::TurnAwayAsk);
	Libs::Link::g_code_shown = false; // the code goes, and the question with it. Another page stays
	TurnAwayTick();
	CHECK(GetState().page == Page::Closed);
	SetState({Page::Main});
	TurnAwayTick();
	CHECK(GetState().page == Page::Main);
	SetState({});
	g_new = {};
}

static bool Button(int id, SDL_GamepadButton button, bool down, uint64_t at_ms = 0) {
	SDL_Event e {};
	e.type           = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
	e.common.timestamp = at_ms * 1000000;
	e.gbutton.which  = static_cast<SDL_JoystickID>(id);
	e.gbutton.button = button;
	e.gbutton.down   = down;
	return ProcessGameMenuInput(e);
}
static void Press(int id, SDL_GamepadButton button, uint64_t at_ms = 0) {
	for (const bool down: {true, false}) (void)Button(id, button, down, down ? at_ms : at_ms + 40);
}
static void Unplug(int id) {
	SDL_Event e {};
	e.type          = SDL_EVENT_GAMEPAD_REMOVED;
	e.gdevice.which = static_cast<SDL_JoystickID>(id);
	CHECK(!ProcessGameMenuInput(e));
}

// Share and Options together: the menu for a pad that a player has, the question for one that nobody has. Each pad has to press both of them.
static void ShareAndOptions() {
	constexpr int  HERE = 5, THERE = 6; // as PadList
	constexpr auto SHARE = SDL_GAMEPAD_BUTTON_BACK, OPTIONS = SDL_GAMEPAD_BUTTON_START;
	for (const auto& [first, second]: {std::pair {SHARE, OPTIONS}, std::pair {OPTIONS, SHARE}}) {
		CHECK(!Button(HERE, first, true) && !Button(THERE, second, true) && !GameMenuOpen()); // one on each
		CHECK(Button(THERE, first, true) && GetState().page == Page::PadJoin && GetState().pad == THERE);
		(void)Button(THERE, first, false);
		(void)Button(THERE, second, false);
		CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_EAST, true) && !GameMenuOpen());
		SetState({Page::Main}); // (that the menu opens by a pad: link_host_tests)
		CHECK(Button(HERE, second, true) && !GameMenuOpen()); // its first one is still down
		Unplug(HERE); // with both of them down
		CHECK(!Button(HERE, first, true) && !Button(HERE, first, false) && !GameMenuOpen());
	}
}

// "Who plays with this controller?": whose place it is, no second player in VR, and it does not stay for ever.
static void WhoPlays() {
	constexpr int HERE = 5, THERE = 6; // as PadList
	const auto    ask  = [](int pad) {
		g_presses.erase(pad); // (as one that has just come)
		(void)Button(pad, SDL_GAMEPAD_BUTTON_BACK, true);
		CHECK(Button(pad, SDL_GAMEPAD_BUTTON_START, true) && GetState().page == Page::PadJoin && GetState().pad == pad);
		(void)Button(pad, SDL_GAMEPAD_BUTTON_BACK, false);
		(void)Button(pad, SDL_GAMEPAD_BUTTON_START, false);
		return V2Build(GetState());
	};
	const auto labels = [](const V2Page& p) {
		std::vector<std::string> all;
		for (const auto& r: p.rows) all.push_back(r.label);
		return all;
	};
	using Lines = std::vector<std::string>;
	auto p      = ask(THERE);
	CHECK(p.header == (Lines {"There (KytyLink)", "Player 1 now: Here"}) && labels(p) == (Lines {"Player 1", "Player 2", "Cancel"}));
	Press(THERE, SDL_GAMEPAD_BUTTON_SOUTH);
	CHECK(!GameMenuOpen() && g_join_timer == 0 && Controller::g_player[THERE] == 0 && Controller::g_player[HERE] == -1);
	Controller::g_name[HERE] = Controller::g_name[THERE] = "DualSense Wireless Controller";
	CHECK(ask(HERE).header == (Lines {"DualSense", "Player 1 now: DualSense (KytyLink)"}));
	Press(HERE, SDL_GAMEPAD_BUTTON_SOUTH);
	Controller::g_name = {{HERE, "Here"}, {THERE, "There"}};
	Controller::g_keyboard = 1; // to itself
	p                      = ask(THERE);
	CHECK(p.header == (Lines {"There (KytyLink)", "Player 1 now: Keyboard"}) && labels(p) == (Lines {"Player 2", "Cancel"}));
	Press(THERE, SDL_GAMEPAD_BUTTON_EAST);
	Controller::g_keyboard = 0;
	// The headset's Sense controllers are player 1 beside a pad, and give up nothing for it.
	Controller::g_player[HERE] = -1;
	Controller::g_player[7]    = 0;
	CHECK(ask(THERE).header.back() == "Player 1 now: VR controllers");
	Controller::g_sense = true;
	CHECK(V2Build(GetState()).header == Lines {"There (KytyLink)"});
	Controller::g_sense = false;
	Controller::g_player[7] = -1; // the app has the place, and its pad is away
	Controller::g_apps      = true;
	CHECK(V2Build(GetState()).header.back() == "Player 1 now: KytyLink");
	Controller::g_apps = false;
	Press(THERE, SDL_GAMEPAD_BUTTON_EAST);
	Controller::g_player = {{HERE, 0}, {THERE, -1}, {7, 1}};

	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	CHECK(labels(ask(THERE)) == (Lines {"Player 1", "Cancel"}));
	Press(THERE, SDL_GAMEPAD_BUTTON_EAST);
	Config::Load({});

	// After 20 seconds it closes, and what was open before is there again.
	CHECK(SDL_Init(SDL_INIT_EVENTS));
	for (const Page before: {Page::Closed, Page::Main}) {
		SetState({before});
		(void)ask(THERE);
		CHECK(g_join_timer != 0 && g_join_until_ns > SDL_GetTicksNS() + 19000000000ull && g_join_until_ns <= SDL_GetTicksNS() + 20000000000ull);
		SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
		CHECK(JoinTick(nullptr, 0, 0) == 1000);
		SDL_Event tick {};
		CHECK(SDL_PollEvent(&tick) && ProcessGameMenuInput(tick) && GetState().page == Page::PadJoin); // (too early: from a question before)
		g_join_until_ns = SDL_GetTicksNS();
		CHECK(ProcessGameMenuInput(tick) && GetState().page == before && g_join_timer == 0 && Controller::g_player[THERE] == -1);
		CHECK(ProcessGameMenuInput(tick) && GetState().page == before);
	}
	// The answer comes a moment too late: it is nobody's, and does nothing to the page beneath. What is held then counts once all is let go.
	for (const bool holds: {false, true}) {
		SetState(V2SettingsState(static_cast<int>(V2Tab::Controllers)));
		(void)ask(THERE);
		const uint64_t now = SDL_GetTicks();
		if (holds) (void)Button(THERE, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true, now);
		g_join_until_ns = 0;
		SDL_Event tick {};
		tick.type      = g_repeat_event;
		tick.user.code = kJoinTick;
		CHECK(ProcessGameMenuInput(tick) && GetState().page == Page::Settings && g_held.load() == 0);
		CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, true, now + 100) && GetState().page == Page::Settings);
		CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_EAST, true, now + 1500) && GetState().page == Page::Settings); // Cross is still down
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_EAST, false, now + 1550);
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, false, now + 1600);
		if (holds) {
			CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, true, now + 1650) && GetState().page == Page::Settings);
			(void)Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, false, now + 1660);
			(void)Button(THERE, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false, now + 1700);
		}
		CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, true, now + 1800) && GetState().page == Page::Pad);
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_SOUTH, false, now + 1900);
	}
	SetState({});
	// Its presses go past the menu for a while, and with them the word that Share was let go.
	(void)Button(THERE, SDL_GAMEPAD_BUTTON_BACK, true);
	GameMenuMissesPad(THERE);
	GameMenuMissesPad(99);
	CHECK(!Button(THERE, SDL_GAMEPAD_BUTTON_START, true) && !GameMenuOpen());
	(void)Button(THERE, SDL_GAMEPAD_BUTTON_START, false);
	SDL_Quit();
}

// Whoever only watches at his app has the question of who plays on his pad, and nothing of anybody else's.
static void TheWatchersPad() {
	constexpr int  HERE = 5, THERE = 6; // as PadList
	constexpr auto CROSS = SDL_GAMEPAD_BUTTON_SOUTH, CIRCLE = SDL_GAMEPAD_BUTTON_EAST;
	const auto     was  = Controller::g_player;
	const auto     asks = [] { return !Button(THERE, SDL_GAMEPAD_BUTTON_BACK, true, 600000) && Button(THERE, SDL_GAMEPAD_BUTTON_START, true, 600010) && GetState().page == Page::PadJoin && GetState().pad == THERE; };
	const auto     lets = [] {
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_BACK, false, 600100);
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_START, false, 600110);
	};
	Controller::g_watches = THERE;
	for (const bool joins: {true, false}) { // also where every pad is a player, this one is none until he says so
		Controller::g_joins = joins;
		g_presses.erase(THERE);
		(void)std::exchange(g_message, {});
		Press(THERE, CROSS, 590000);
		CHECK(std::exchange(g_message, {}) == "There (KytyLink) has no player|View + Menu: play with it");
		Press(THERE, CIRCLE, 595000); // once a minute
		CHECK(g_message.empty());
		CHECK(asks());
		lets();
		Press(THERE, CROSS, 601000);
		CHECK(!GameMenuOpen() && Controller::g_player[THERE] == 0);
		// From now on the menu is his as anybody's.
		SetState({Page::ConfirmLeave});
		Press(THERE, CIRCLE, 603000);
		CHECK(!GameMenuOpen());
		Controller::g_player = was;
	}
	Controller::g_joins = true;
	// A menu that somebody else has open: he moves nothing in it, and does not close it.
	SetState({Page::Main});
	const auto before = GetState();
	for (const auto button: {SDL_GAMEPAD_BUTTON_DPAD_DOWN, CROSS, SDL_GAMEPAD_BUTTON_WEST, CIRCLE}) {
		CHECK(Button(THERE, button, true, 610000) && GetState().page == before.page && GetState().selected == before.selected);
		(void)Button(THERE, button, false, 610040);
	}
	// His PS button asks who plays, and the menu is there again after it. Over a question that waits for an answer it does nothing.
	CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, true, 611000) && GetState().page == Page::PadJoin && GetState().pad == THERE);
	(void)Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, false, 611040);
	Press(THERE, CIRCLE, 612000);
	CHECK(GetState().page == Page::Main);
	SetState({Page::ConfirmLeave});
	Press(THERE, SDL_GAMEPAD_BUTTON_GUIDE, 613000);
	CHECK(GetState().page == Page::ConfirmLeave);
	SetState({});
	// What another player holds down in it is let go on his pad alone: an arrow that repeats, and Triangle for a row's reset.
	CHECK(SDL_Init(SDL_INIT_EVENTS));
	SetState(V2SettingsState(static_cast<int>(V2Tab::Controllers)));
	for (const bool watched: {false, true}) { // (also when he only watches from the middle of it on)
		Controller::g_watches = watched ? 0 : THERE;
		(void)Button(HERE, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true, 614000);
		(void)Button(HERE, SDL_GAMEPAD_BUTTON_NORTH, true, 614010);
		CHECK(g_held.load() != 0 && g_reset_since.load() != 0);
		if (watched) {
			Controller::g_watches      = HERE;
			Controller::g_player[HERE] = -1;
		} else {
			for (const auto button: {SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_NORTH}) Press(THERE, button, 614100);
			CHECK(g_held.load() != 0 && g_reset_since.load() != 0);
		}
		(void)Button(HERE, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false, 614200);
		(void)Button(HERE, SDL_GAMEPAD_BUTTON_NORTH, false, 614210);
		CHECK(g_held.load() == 0 && g_reset_since.load() == 0);
	}
	Controller::g_player  = was;
	Controller::g_watches = THERE;
	SetState({});
	SDL_Quit();
	// Nor the question of another pad, which any player can take away.
	Controller::g_player[HERE] = -1;
	(void)Button(HERE, SDL_GAMEPAD_BUTTON_BACK, true, 620000);
	CHECK(Button(HERE, SDL_GAMEPAD_BUTTON_START, true, 620010) && GetState().pad == HERE);
	CHECK(Button(THERE, CIRCLE, true, 620020) && GetState().page == Page::PadJoin && GetState().pad == HERE);
	(void)Button(THERE, CIRCLE, false, 620030);
	Controller::g_watches = 0;
	CHECK(Button(THERE, CIRCLE, true, 620040) && !GameMenuOpen());
	(void)Button(THERE, CIRCLE, false, 620050);
	Unplug(HERE);
	// His own, taken away by somebody else or closed by itself, does not come again at once: it holds back everybody's input. One line says so. He may cancel it himself and ask again.
	Controller::g_watches = THERE;
	Controller::g_player  = was;
	CHECK(SDL_Init(SDL_INIT_EVENTS));
	const auto ask = [](uint64_t at) {
		CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, true, at));
		(void)Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, false, at + 40);
		return GetState().page == Page::PadJoin;
	};
	const auto key = [](SDL_Keycode code, uint64_t at_ms) {
		for (const bool down: {true, false}) {
			SDL_Event e {};
			e.type             = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
			e.common.timestamp = at_ms * 1000000;
			e.key.key          = code;
			e.key.scancode     = SDL_GetScancodeFromKey(code, nullptr);
			e.key.down         = down;
			CHECK(ProcessGameMenuInput(e));
		}
	};
	uint64_t at = 700000;
	for (const int way: {0, 1, 2, 3, 4}) {
		if (way == 4) { // by the clock's time
			g_presses.erase(THERE);
			at = SDL_GetTicks();
		}
		(void)std::exchange(g_message, {});
		CHECK(ask(at));
		uint64_t over = at + 5000;
		switch (way) {
			case 0: Press(HERE, CIRCLE, over); break;
			case 1: Press(HERE, SDL_GAMEPAD_BUTTON_GUIDE, over); break;
			case 2: key(SDLK_ESCAPE, over); break;
			case 3: key(SDLK_F10, over); break;
			default:
				JoinTimeout();
				over = SDL_GetTicks();
				break;
		}
		CHECK(!GameMenuOpen() && g_message.empty());
		for (const uint64_t after: {1000, 30000, 59000}) {
			CHECK(!ask(over + after) && !GameMenuOpen());
			CHECK(std::exchange(g_message, {}) == (after == 1000 ? "Who plays?|Kyty asks again in a minute" : ""));
		}
		CHECK(ask(over + 61000));
		Press(THERE, CIRCLE, over + 62000);
		CHECK(ask(over + 63000));
		Press(THERE, CIRCLE, over + 64000);
		at += 200000;
	}
	// Beside a player's pad that Steam may have made of it, his question waits a moment as anybody's does (CopyOfAPlayersPad), and then it comes.
	Controller::g_joins  = false;
	Controller::g_steams = HERE;
	(void)Button(HERE, SDL_GAMEPAD_BUTTON_LEFT_STICK, false, at); // (it is there)
	SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
	CHECK(!ask(at) && !GameMenuOpen());
	SDL_Event waited {};
	CHECK(SDL_WaitEventTimeout(&waited, 10000) && ProcessGameMenuInput(waited) && GetState().page == Page::PadJoin && GetState().pad == THERE);
	Press(THERE, CIRCLE, at + 1000);
	Controller::g_joins  = true;
	Controller::g_steams = 0;
	SDL_Quit();
	Controller::g_watches = 0;
	Unplug(THERE);
	Controller::g_player = was;
}

// A pad that no player has is used: one line, by that pad's names for the buttons, and nothing else happens.
static void NobodysPad() {
	constexpr int  HERE = 5, THERE = 6, HANDS = 7; // as PadList
	constexpr auto CROSS = SDL_GAMEPAD_BUTTON_SOUTH, SHARE = SDL_GAMEPAD_BUTTON_BACK, OPTIONS = SDL_GAMEPAD_BUTTON_START;
	const auto     told  = [] { return std::exchange(g_message, {}); };
	const auto     plug  = [](int id, uint64_t at_ms) {
		SDL_Event e {};
		e.type             = SDL_EVENT_GAMEPAD_ADDED;
		e.common.timestamp = at_ms * 1000000;
		e.gdevice.which    = static_cast<SDL_JoystickID>(id);
		CHECK(!ProcessGameMenuInput(e));
	};
	const std::string line = "There (KytyLink) has no player|View + Menu: play with it";
	const auto        was  = Controller::g_player;
	(void)told();
	for (int id: {HERE, THERE, HANDS}) plug(id, 1000);
	Press(HERE, CROSS, 5000); // it has a player
	CHECK(told().empty());
	CHECK(!Button(THERE, CROSS, true, 6000) && told().empty() && !Button(THERE, CROSS, false, 6100) && told() == line); // (the title gets both, as before)
	CHECK(Controller::g_player == was && !GameMenuOpen());
	Press(THERE, CROSS, 7000); // once a minute
	Press(THERE, OPTIONS, 65900);
	CHECK(told().empty());
	Press(THERE, OPTIONS, 66200); // one of the two alone
	CHECK(told() == line);
	Controller::g_player[HANDS] = -1; // each pad has a minute of its own
	Press(HANDS, CROSS, 66500);
	CHECK(told() == "VR controllers have no player|Menu + View: play with it");
	Controller::g_player[HANDS] = 1;

	// Both together ask, and that is all: also when the question is declined and the buttons are let go one after the other.
	CHECK(!Button(THERE, SHARE, true, 200000) && Button(THERE, OPTIONS, true, 200010) && GetState().page == Page::PadJoin);
	(void)Button(THERE, SHARE, false, 200100);
	CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_EAST, true, 201000) && !GameMenuOpen());
	(void)Button(THERE, OPTIONS, false, 201100);
	(void)Button(THERE, SDL_GAMEPAD_BUTTON_EAST, false, 201200);
	Press(THERE, CROSS, 230000); // who has just been asked knows the way
	CHECK(told().empty());

	// While the menu is open the press is nothing to the game, nor when it opens before the button is let go.
	SetState({Page::FallbackAsk});
	Press(THERE, SDL_GAMEPAD_BUTTON_LEFT_STICK, 300000);
	SetState({});
	(void)Button(THERE, CROSS, true, 301000);
	SetState({Page::FallbackAsk});
	(void)Button(THERE, CROSS, false, 301100);
	SetState({});
	SetState({Page::ConfirmLeave}); // and one that closes it was the menu's
	Press(THERE, SDL_GAMEPAD_BUTTON_EAST, 301500);
	CHECK(!GameMenuOpen());
	// A player has it by the time it is let go.
	(void)Button(THERE, CROSS, true, 302000);
	Controller::g_player[THERE] = 2;
	(void)Button(THERE, CROSS, false, 302100);
	Controller::g_player[THERE] = -1;
	// What a pad brings when it comes.
	plug(THERE, 400000);
	Press(THERE, CROSS, 400900);
	CHECK(told().empty());
	Press(THERE, CROSS, 401100);
	CHECK(told() == line);
	// A stick is no press, wherever it is.
	SDL_Event stick {};
	stick.type            = SDL_EVENT_GAMEPAD_AXIS_MOTION;
	stick.common.timestamp = 500000ull * 1000000;
	stick.gaxis.which     = THERE;
	for (const int value: {300, -900, 32767}) {
		stick.gaxis.value = static_cast<Sint16>(value);
		CHECK(!ProcessGameMenuInput(stick));
	}
	CHECK(told().empty());

	// One of the two is Steam's copy of the other: whichever says it first, and also when the player closes the menu with it.
	for (const int copy: {THERE, HERE}) {
		Controller::g_steams = copy;
		for (const auto& [here, there]: {std::pair {0, 15}, std::pair {15, 0}}) {
			plug(THERE, 1000);
			const uint64_t at = here < there ? 600000 : 605000;
			(void)Button(here < there ? HERE : THERE, CROSS, true, at);
			(void)Button(here < there ? THERE : HERE, CROSS, true, at + 15);
			(void)Button(THERE, CROSS, false, at + 80);
			(void)Button(HERE, CROSS, false, at + 90);
			CHECK(told().empty());
		}
		SetState({Page::ConfirmLeave});
		CHECK(Button(HERE, SDL_GAMEPAD_BUTTON_EAST, true, 610000) && !GameMenuOpen());
		Press(THERE, SDL_GAMEPAD_BUTTON_EAST, 610015);
		(void)Button(HERE, SDL_GAMEPAD_BUTTON_EAST, false, 610090);
		CHECK(told().empty());
		Press(HERE, CROSS, 620000); // it is not one: its presses are its own
		Press(THERE, CROSS, 620500);
		CHECK(told() == line);
	}
	Controller::g_steams       = THERE; // neither of the two has a player: one line, by the name of the first
	Controller::g_player[HERE] = -1;
	for (const bool here_first: {true, false}) {
		const uint64_t at = here_first ? 640000 : 800000;
		(void)Button(here_first ? HERE : THERE, CROSS, true, at);
		(void)Button(here_first ? THERE : HERE, CROSS, true, at + 15);
		(void)Button(HERE, CROSS, false, at + 80);
		const auto one = told();
		(void)Button(THERE, CROSS, false, at + 90);
		const auto two = told();
		CHECK(one == (here_first ? "Here has no player|Share + Options: play with it" : "") && two == (here_first ? "" : line));
	}
	Controller::g_player[HERE] = 0;
	Controller::g_steams       = 0;
	plug(THERE, 1000);
	Press(HERE, CROSS, 630000); // two that are pressed at the same time by two people
	Press(THERE, CROSS, 630010);
	CHECK(told() == line);

	// Nothing that could be answered: no place at all, or every pad is a player anyway.
	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	Controller::g_keyboard = 1;
	Press(THERE, CROSS, 700000);
	CHECK(told().empty());
	for (const uint64_t at: {701000, 702000}) { // asked for, there is no question with Cancel alone: one line, once a minute as well
		CHECK(!Button(THERE, SHARE, true, at) && Button(THERE, OPTIONS, true, at + 10) && !GameMenuOpen());
		(void)Button(THERE, SHARE, false, at + 100);
		(void)Button(THERE, OPTIONS, false, at + 110);
		CHECK(told() == (at == 701000 ? "Keyboard is player 1|F8 on it: another player" : ""));
	}
	CHECK(Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, true, 770000) && !GameMenuOpen() && told() == "Keyboard is player 1|F8 on it: another player");
	(void)Button(THERE, SDL_GAMEPAD_BUTTON_GUIDE, false, 770100);
	plug(THERE, 1000);
	Controller::g_keyboard = 0;
	Config::Load({});
	Controller::g_joins = false;
	Press(THERE, CROSS, 710000);
	CHECK(told().empty());
	Controller::g_joins = true;
	Press(THERE, CROSS, 720000);
	CHECK(told() == line);
	const auto its = Controller::g_there;
	const auto way = [](Controller::MenuButtons by) {
		Controller::g_there = std::move(by);
		V2Page p;
		V2ControllerRows(p, {});
		CHECK(p.status.size() == 1);
		return p.status[0];
	};
	CHECK(way(its) == "Another controller joins with View + Menu, or its Xbox button." && way({"Select + Start", ""}) == "Another controller joins with Select + Start.");
	CHECK(way({"", ""}) == "Another controller joins with Share + Options, or its PS button."); // (it is not that one)
	Press(THERE, CROSS, 790000);
	CHECK(told() == "There (KytyLink) has no player|Kyty's menu, Controllers: its player");
	CHECK(way({"", "Home button"}) == "Another controller joins with its Home button.");
	Press(THERE, CROSS, 860000);
	CHECK(told() == "There (KytyLink) has no player|Home button: play with it");
	Controller::g_there = its;

	V2Page p;
	Controller::g_player[THERE] = 2;
	p                           = {};
	V2ControllerRows(p, {});
	CHECK(p.status == std::vector<std::string> {"Another controller joins with Share + Options, or its PS button."});
	Controller::g_player = was;
	for (int id: {HERE, THERE, HANDS}) Unplug(id);
	CHECK(g_presses.empty());
}

// A player with one controller, of which Steam has made another one: Share and Options, or PS, comes from both. The menu closes once, and nobody is asked who plays, whichever of
// the two says it first; the question does not come up for a moment either. (That it opens once: link_host_tests.)
static void CopyOfAPlayersPad() {
	constexpr int  HERE = 5, THERE = 6; // as PadList; HERE plays
	constexpr auto SHARE = SDL_GAMEPAD_BUTTON_BACK, OPTIONS = SDL_GAMEPAD_BUTTON_START, PS = SDL_GAMEPAD_BUTTON_GUIDE;
	const auto     was = Controller::g_player;
	CHECK(SDL_Init(SDL_INIT_EVENTS));
	const auto down = [](int pad, bool pair, uint64_t at_ms) {
		if (pair) (void)Button(pad, SHARE, true, at_ms);
		CHECK(Button(pad, pair ? OPTIONS : PS, true, at_ms));
	};
	const auto up = [](int pad, uint64_t at_ms) {
		for (const auto button: {SHARE, OPTIONS, PS}) (void)Button(pad, button, false, at_ms);
	};
	const auto waited = [] { // for as long as the other pad may take
		SDL_Event e {};
		CHECK(SDL_WaitEventTimeout(&e, 10000) && e.type == g_repeat_event && e.user.code == kCopyTick);
		CHECK(ProcessGameMenuInput(e));
	};
	const auto no_question = [] {
		SDL_Event e {};
		CHECK(g_join_waits.pad == 0 && g_join_timer == 0 && !SDL_WaitEventTimeout(&e, 200));
	};
	g_presses.clear();
	SetState({});
	g_message.clear();
	uint64_t at = 1000000;
	for (const int copy: {THERE, HERE}) {
		Controller::g_steams = copy;
		for (const bool pair: {true, false}) {
			for (const int first: {HERE, THERE}) {
				const int second = first == HERE ? THERE : HERE;
				(void)Button(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, false, at); // (it is there)
				SetState({Page::Main});
				down(first, pair, at);
				CHECK(GetState().page == (first == HERE ? Page::Closed : Page::Main));
				down(second, pair, at + 90);
				CHECK(!GameMenuOpen());
				up(first, at + 95);
				up(second, at + 99);
				no_question();
				CHECK(!GameMenuOpen() && g_message.empty());
				at += 1000;
			}
		}
		// Somebody else with that pad, for the other one says nothing: he is asked a moment later.
		down(THERE, true, at);
		up(THERE, at + 50);
		CHECK(!GameMenuOpen() && g_message.empty());
		waited();
		CHECK(GetState().page == Page::PadJoin && GetState().pad == THERE);
		Press(THERE, SDL_GAMEPAD_BUTTON_EAST, at + 1000);
		// A second later than the player's, it is no copy of his press; and a pad that goes meanwhile is not asked.
		SetState({Page::Main});
		down(HERE, false, at + 2000);
		up(HERE, at + 2060);
		CHECK(!GameMenuOpen());
		down(THERE, false, at + 3000);
		Unplug(THERE);
		waited();
		CHECK(!GameMenuOpen());
		at += 10000;
	}
	// Neither has a player: the question is the first one's, and the copy's PS does not close it.
	Controller::g_player[HERE] = -1;
	down(HERE, false, at);
	CHECK(GetState().page == Page::PadJoin && GetState().pad == HERE);
	down(THERE, false, at + 20);
	CHECK(GetState().page == Page::PadJoin);
	down(THERE, false, at + 2000); // (somebody else's does)
	CHECK(!GameMenuOpen());
	up(HERE, at + 2010);
	Controller::g_steams = 0;
	Controller::g_player = was;
	for (int id: {HERE, THERE}) Unplug(id);
	SDL_Quit();
}

// The pad of a device that may not end the title in this menu (FarPad::MayLeave) has no say in who else gets in either.
static void PadWithoutTheRight() {
	using May = Libs::Link::NewDevices::May;
	class Pad final: public Controller::FarPad {
	public:
		Controller::FarPadState Look() override { return {}; }
		void                    Motors(uint16_t, uint16_t) override {}
		[[nodiscard]] bool      MayLeave() const override { return may; }
		bool                    may = false;
	};
	constexpr int THERE = 6, HERE = 5; // as PadList
	const auto    pad   = std::make_shared<Pad>();
	Controller::FarPads::Add(THERE, pad);
	const auto cross = [](int id) { Press(id, SDL_GAMEPAD_BUTTON_SOUTH); };
	const auto left  = [](int id) { Press(id, SDL_GAMEPAD_BUTTON_DPAD_LEFT); };
	g_devices        = {{.id = "aa", .name = "One", .days = 1}};
	const auto all   = [&](int id, bool may) {
		g_new.may = May::Blocked;
		SetState({Page::LinkedDevices});
		cross(id);
		CHECK((g_new.may == May::Allowed) == may);
		g_new.may = May::Blocked;
		left(id);
		CHECK((g_new.may == May::Allowed) == may);
		SetState({Page::LinkedDevices, 1});
		cross(id);
		CHECK((GetState().page == Page::UnpairAsk) == may);
		MenuState ask {Page::UnpairAsk}; // somebody at the TV has opened the question
		ask.device = "zz";
		g_unpaired.clear();
		SetState(ask);
		cross(id);
		CHECK((g_unpaired == "zz") == may);
		g_new = {.may = May::Allowed, .code = "123456", .device = "Phone"};
		SetState({Page::LinkedDevices, 2});
		cross(id);
		CHECK((GetState().page == Page::TurnAwayAsk) == may);
		for (const int row: {0, 1}) {
			g_turned_away = 0;
			SetState({Page::TurnAwayAsk, row});
			cross(id);
			CHECK((g_turned_away == 1) == may && (g_new.may == May::Blocked) == (may && row == 1));
			g_new.may = May::Allowed;
		}
		g_new = {};
	};
	all(THERE, false);
	all(HERE, true); // (the one before has left nothing behind)
	pad->may = true;
	all(THERE, true);

	// The page itself, and what the button that opens the menu shows while there is a code.
	setenv("KYTY_KYTYLINK", "1", 1);
	g_link                   = {Vr::LinkStatus::Kind::Ready, {}};
	Libs::Link::g_code_shown = true;
	pad->may                 = false;
	for (const bool may: {false, true}) {
		const AsPad as(may ? HERE : THERE);
		SetState({Page::Main});
		Row(V2KytyLinkRow).activate();
		CHECK(GetState().page == (may ? Page::LinkedDevices : Page::Main) && V2FirstPage().page == (may ? Page::TurnAwayAsk : Page::Main));
	}
	Libs::Link::g_code_shown = false;
	unsetenv("KYTY_KYTYLINK");
	SetState({});
	g_link    = {};
	g_devices = {};
	Controller::FarPads::Remove(THERE);
}

// A pad that is not plugged in here is a row like others.
static V2Row PadRowOf(const char* label) {
	V2Page page;
	V2PadRows(page, {.page = Page::Pad, .pad = 7, .all_games = false});
	for (auto& r: page.rows) {
		if (r.label == label) {
			return std::move(r);
		}
	}
	return {};
}

static void ControllerRows() {
	V2Page p;
	V2ControllerRows(p, {});
	CHECK(p.rows.size() >= 4 && p.rows[0].label == "Here" && p.rows[0].detail == "Wireless, 30%" && p.rows[0].value == "Player 1");
	CHECK(p.rows[1].label == "There" && p.rows[1].detail == "KytyLink, 80%" && p.rows[1].value == "None" && p.rows[1].step && p.rows[1].activate);
	CHECK(p.rows[2].label == "VR controllers" && p.rows[2].detail == "Headset, right only" && p.rows[2].value == "Player 2" && p.rows[2].desc != "As Sense controllers.");
	CHECK(p.rows[3].label == "Keyboard");
	Controller::g_sense = true;
	p                   = {};
	V2ControllerRows(p, {});
	CHECK(p.rows[2].desc == "As Sense controllers." && p.rows[1].desc != "As Sense controllers.");
	using R = std::vector<PadRow>;
	CHECK((PadPageRows(7) == R {PadRow::Player, PadRow::Vibration, PadRow::Grip, PadRow::Mapping, PadRow::Back}) && (PadPageRows(99) == R {PadRow::Back}));
	CHECK((PadPageRows(5) == R {PadRow::Player, PadRow::Vibration, PadRow::Triggers, PadRow::Speaker, PadRow::Mapping, PadRow::Back})); // no pad of this machine has them
	Controller::PadProfiles::g_title = "PPSA00001";
	CHECK((PadPageRows(7) == R {PadRow::Player, PadRow::Scope, PadRow::Vibration, PadRow::Grip, PadRow::Mapping, PadRow::Back}));
	// How the grip gives L1 and R1: a row that does nothing with these controllers is grey and says why.
	using namespace Controller::PadProfiles;
	const auto row = PadRowOf;
	CHECK(row("Grip").value == "Default (Light)" && !row("Grip").greyed);
	g_grip = 1;
	CHECK(row("Grip").value == "All games: Firm" && row("Grip").greyed && row("Grip").desc.starts_with("Light is used"));
	Vr::g_right.stages = true;
	CHECK(!row("Grip").greyed);
	g_grip = 2;
	CHECK(row("Grip").value == "All games: Off" && row("Grip").greyed && row("Grip").desc.starts_with("Light is used"));
	Vr::g_right.has = Vr::VR_BUTTON_BUMPER;
	CHECK(!row("Grip").greyed);
	g_shipped_grip = 0;
	CHECK(row("Grip").value == "Game default: Light");
	CHECK(row("Angle").label.empty()); // (it is there only where it does something: Pointing)
}

// A start of its own without KYTY_VR_HAND_POSE=0, which is read once: the row Angle.
static void Pointing() {
	using namespace Controller::PadProfiles;
	using R = std::vector<PadRow>;
	CHECK((PadPageRows(7) == R {PadRow::Player, PadRow::Vibration, PadRow::Grip, PadRow::HandAngle, PadRow::Mapping, PadRow::Back}));
	CHECK((PadPageRows(5) == R {PadRow::Player, PadRow::Vibration, PadRow::Triggers, PadRow::Speaker, PadRow::Mapping, PadRow::Back}));
	CHECK(PadRowOf("Angle").value == "Default (0)" && PadRowOf("Angle").greyed && PadRowOf("Angle").desc == "No effect: the headset does not tell where they point.");
	Vr::g_right.points = true;
	g_angle            = 29;
	CHECK(PadRowOf("Angle").value == "-1 degree" && !PadRowOf("Angle").greyed);
	g_angle = 35;
	CHECK(PadRowOf("Angle").value == "+5 degrees");
}

// The headset's controllers have A, B, X and Y: the hints name those as soon as they were used last, and only then.
static void ButtonNames() {
	const auto named = [](const char* desc, const char* warn) {
		V2Page p;
		V2Row  r;
		r.label = r.value = "Cross: x"; // (a row's own words are not a hint)
		r.desc            = desc;
		p.rows.push_back(r);
		p.warn.emplace_back(warn);
		p = V2Named(std::move(p));
		CHECK(p.rows[0].label == "Cross: x" && p.rows[0].value == "Cross: x");
		return p.rows[0].desc + "|" + p.warn[0];
	};
	const std::string square = std::string(kIconSquare) + " applies. ";
	const std::string plain  = square + "Left / Right: the player. Cross: its settings. Cross: more.|Cross on Decky plugin tries again.";
	const auto        text   = [&] { return named((square + "Left / Right: the player. Cross: its settings. Cross: more.").c_str(), "Cross on Decky plugin tries again."); };
	CHECK(V2IconLetter(V2Icon::Cross) == nullptr && text() == plain);
	Controller::g_used_last = true;
	const auto letter       = [](V2Icon icon) { return std::string(V2IconLetter(icon)); };
	CHECK(letter(V2Icon::Cross) == "A" && letter(V2Icon::Circle) == "B" && letter(V2Icon::Square) == "X" && letter(V2Icon::Triangle) == "Y");
	CHECK(V2IconLetter(V2Icon::L1) == nullptr && V2IconLetter(V2Icon::R1) == nullptr);
	CHECK(text() == "X applies. Left / Right: the player. A: its settings. A: more.|A on Decky plugin tries again.");
	CHECK(named("Double Cross on it, Crossfade: on", "") == "Double A on it, Crossfade: on|");
	Controller::g_used_last = false;
	CHECK(text() == plain);
}

static bool g_hdr = false;
bool        PresentationHdr() noexcept { return g_hdr; }

// The headset's picture has the cards, but neither the sheet that darkens the game behind them nor the HDR page's pattern.
static void ForTheTvOnly() {
	ImGui::CreateContext();
	auto& io       = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = {1920.0f, 1080.0f};
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	const auto frame = [](auto draw) {
		ImGui::NewFrame();
		TvOnly::NewFrame();
		draw();
		auto*      list  = ImGui::GetBackgroundDrawList();
		const auto count = [list](auto which) { return std::count_if(list->VtxBuffer.begin(), list->VtxBuffer.end(), which); };
		const auto seen  = [](const ImDrawVert& v) { return (v.col & IM_COL32_A_MASK) != 0; };
		const auto edge  = [&seen](const ImDrawVert& v) { return seen(v) && (v.pos.x == 0.0f || v.pos.x == 1920.0f) && (v.pos.y == 0.0f || v.pos.y == 1080.0f); };
		const auto code  = [&seen](const ImDrawVert& v) { return seen(v) && v.uv.x > 2.0f; };
		std::array<long, 6> n {count(seen), count(edge), count(code)};
		{
			TvOnly::Out out;
			out.Take(*list);
			n[3] = count(seen), n[4] = count(edge), n[5] = count(code);
		}
		CHECK(count(seen) == n[0]); // (the next app gets it)
		ImGui::EndFrame();
		return n;
	};
	const auto card = frame([] { (void)DrawMessageCard({.text = "Save?", .buttons = {"Yes", "No"}}, {1920, 1080}); });
	CHECK(card[1] == 4 && card[4] == 0 && card[3] == card[0] - 4 && card[3] > 100);
	const auto saves = frame([] { (void)DrawSaveListCard("Saves", {{.title = "One"}}, 0, "", {1920, 1080}); });
	CHECK(saves[1] == 4 && saves[4] == 0 && saves[3] == saves[0] - 4);
	g_hdr              = true;
	const auto pattern = frame([] { V2HdrPattern({1920.0f, 1080.0f}, 0); });
	CHECK(pattern[2] == 7 * 4 && pattern[5] == 0 && pattern[3] == 0);
	const auto none = frame([] { ImGui::GetBackgroundDrawList()->AddRectFilled({0.0f, 0.0f}, {1920.0f, 1080.0f}, IM_COL32(0, 0, 0, 150)); });
	CHECK(none[1] == 4 && none[4] == 4); // (nothing is left of the frame before; what is not marked stays)
	// The code of a new device, all of its card: for an app whose device has no say in who gets in. What lies over it otherwise stays, and so does what is behind.
	ImGui::NewFrame();
	TvOnly::NewFrame();
	auto* const front = ImGui::GetForegroundDrawList();
	auto* const back  = ImGui::GetBackgroundDrawList();
	const auto  seen  = [](const ImDrawList* list) { return std::count_if(list->VtxBuffer.begin(), list->VtxBuffer.end(), [](const ImDrawVert& v) { return (v.col & IM_COL32_A_MASK) != 0; }); };
	front->AddRectFilled({10.0f, 10.0f}, {20.0f, 20.0f}, IM_COL32_WHITE);
	DimBehind(back, {1920.0f, 1080.0f}, 160);
	const auto before = seen(front), behind = seen(back);
	DrawCodeCard("123456", "Phone", PerformanceOverlayEdges {}, {1920, 1080});
	CHECK(before > 0 && seen(front) > before + 100);
	{
		TvOnly::Out out;
		out.Take(*front);
		CHECK(seen(front) == before && seen(back) == behind && behind > 0);
	}
	CHECK(seen(front) > before + 100);
	// The performance overlay is for every app but the one that has it apart.
	const auto plain = seen(back);
	{
		const TvOnly mark(back, TvOnly::What::Figures);
		back->AddRectFilled({5.0f, 5.0f}, {9.0f, 9.0f}, IM_COL32_WHITE);
	}
	{
		TvOnly::Out out;
		out.Take(*back);
		CHECK(seen(back) == plain - behind + 4);
		out.Take(*back, TvOnly::What::Figures);
		CHECK(seen(back) == plain - behind);
	}
	CHECK(seen(back) == plain + 4);
	ImGui::EndFrame();
}

// What the player sees of pairing. The code stands in tiles of its own, and nothing that a device calls itself gets there or looks like it.
static void Pictures(const char* folder) {
	auto& io = ImGui::GetIO();
	for (const char* path: {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf"}) {
		if (std::filesystem::exists(path) && g_menu_font == nullptr) SetGameMenuFont(io.Fonts->AddFontFromFileTTF(path));
	}
	const auto picture = [&](int w, int h, const MenuState& state, const char* name) {
		io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
		SetState(state);
		for (int i = 0; i < 2; i++) { // (a window is there with the second frame)
			ImGui::NewFrame();
			TvOnly::NewFrame();
			const vk::Extent2D extent {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
			DrawGameMenu(extent);
			if (!g_new.code.empty()) DrawCodeCard(g_new.code, g_new.device, PerformanceOverlayEdges {}, extent);
			ImGui::Render();
			if (i == 0) MenuPicture textures(1, 1, 0);
		}
		MenuPicture drawn(w, h, IM_COL32(70, 96, 120, 255));
		SetState({});
		if (folder != nullptr) CHECK(drawn.Save(std::string(folder) + "/" + name + "-" + std::to_string(w) + ".bmp"));
		return drawn;
	};
	using May = Libs::Link::NewDevices::May;
	setenv("KYTY_KYTYLINK", "1", 1);
	g_link    = {Vr::LinkStatus::Kind::Connected, "Living room"};
	g_devices = {{.id = "aa", .name = "Living room", .connected = true, .days = 0}, {.id = "bb", .name = "Deck", .days = 0}, {.id = "cc", .name = "Steam Frame", .days = 1}, {.id = "dd", .name = "Phone", .days = 3}};
	g_link.version = "1.2.3";
	V2Page console;
	V2ConsoleRows(console);
	MenuState at_link = V2SettingsState(static_cast<int>(V2Tab::Console));
	at_link.selected  = static_cast<int>(std::ranges::find(console.rows, "KytyLink", &V2Row::label) - console.rows.begin());
	for (const auto& [w, h]: {std::pair {1920, 1080}, std::pair {3840, 2160}, std::pair {1280, 800}}) {
		(void)picture(w, h, at_link, "console-link");
		(void)picture(w, h, {Page::LinkedDevices}, "devices");
		g_new = {.may = May::Allowed};
		(void)picture(w, h, {Page::LinkedDevices}, "devices-allowed");
		g_new = {.unsaved = true};
		(void)picture(w, h, {Page::LinkedDevices}, "devices-unsaved");
		MenuState ask {Page::UnpairAsk};
		ask.device = "cc";
		(void)picture(w, h, ask, "unpair");
		(void)picture(w, h, {Page::ConfirmExit, ConfirmCancel}, "exit"); // (beside it the boxes of BoxPictures: one look)
		g_new = {.may = May::Allowed, .code = "482917", .device = "Tablet"};
		(void)picture(w, h, {Page::LinkedDevices, 5}, "devices-code");
		(void)picture(w, h, {Page::TurnAwayAsk}, "turn-away");
		const auto card = picture(w, h, {}, "code");
		Controller::g_used_last = true;
		CHECK(picture(w, h, {}, "code-headset").pixels != card.pixels); // (another way to the menu)
		Controller::g_used_last = false;
		// A name as long as they come, made to look like a code, changes nothing where the digits are, and nothing outside of the card.
		g_new.device     = "THE CODE IS 123 WWWWWWWW"; // (24 characters and three digits: what the library leaves of one)
		const auto wrong = picture(w, h, {}, "code-stranger");
		int        other = 0, first = h, last = 0;
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				if (const auto fx = static_cast<float>(x), fy = static_cast<float>(y); card.At(fx, fy) != wrong.At(fx, fy)) {
					other++;
					first = std::min(first, y);
					last  = std::max(last, y);
				}
			}
		}
		const float s = static_cast<float>(h) / 2160.0f, top = static_cast<float>(h) * 0.05f;
		CHECK(other > 0 && static_cast<float>(first) > top + (56.0f + 48.0f + 28.0f + 200.0f + 56.0f) * s && static_cast<float>(last) < top + 492.0f * s + 1.0f);
		g_new.code       = "482918"; // and the code nothing where the name is
		const auto digit = picture(w, h, {}, "code-other");
		for (int y = static_cast<int>(top + 390.0f * s); y < h; y++) {
			for (int x = 0; x < w; x++) CHECK(digit.At(static_cast<float>(x), static_cast<float>(y)) == wrong.At(static_cast<float>(x), static_cast<float>(y)));
		}
		CHECK(digit.pixels != wrong.pixels);
		g_new = {};
	}
	g_devices = {};
	g_link    = {};
	unsetenv("KYTY_KYTYLINK");

	// The question of a pad that joins, with whose place it is, and the page that says how one joins.
	const auto was        = std::pair {Controller::g_player, Controller::g_name};
	Controller::g_player  = {{5, -1}, {6, 0}, {7, -1}};
	Controller::g_name    = {{5, "DualSense Wireless Controller"}, {6, "Steam Controller"}};
	MenuState who {Page::PadJoin};
	who.pad               = 5;
	const auto controls   = V2SettingsState(static_cast<int>(V2Tab::Controllers));
	for (const auto& [w, h]: {std::pair {1920, 1080}, std::pair {1280, 800}}) {
		const auto flat = picture(w, h, who, "who-plays");
		Config::ConfigOptions options;
		options.vr_enabled = true;
		Config::Load(options);
		CHECK(picture(w, h, who, "who-plays-vr").pixels != flat.pixels);
		Config::Load({});
		(void)picture(w, h, controls, "controllers");
	}
	std::tie(Controller::g_player, Controller::g_name) = was;
}

// The on-screen keyboard without its picture: every key can be reached, and the caret is always in sight.
static void KeyboardKeys() {
	using namespace Keyboard;
	for (const bool number: {false, true}) {
		for (const int page: {0, 1, 2}) {
			for (const bool multiline: {false, true}) {
				const auto rows = Keys({.number = number, .mode = {.page = page}, .multiline = multiline});
				std::vector<At> reached {{0, 0}};
				for (size_t i = 0; i < reached.size(); i++) {
					for (const auto& [right, down]: {std::pair {1, 0}, std::pair {-1, 0}, std::pair {0, 1}, std::pair {0, -1}}) {
						const auto to = Move(rows, reached[i], right, down);
						CHECK(to.row >= 0 && to.row < static_cast<int>(rows.size()) && to.column >= 0 && to.column < static_cast<int>(rows[static_cast<size_t>(to.row)].size()));
						if (std::ranges::find(reached, to) == reached.end()) reached.push_back(to);
					}
				}
				size_t all = 0;
				for (const auto& row: rows) {
					all += row.size();
					float end = -0.001f;
					for (const auto& key: row) {
						CHECK(key.x >= end && key.w > 0.0f);
						end = key.x + key.w;
					}
					CHECK(end < 1.001f);
				}
				CHECK(reached.size() == all);
				CHECK(Find(rows, Action::Newline).has_value() == (multiline && !number) && Find(rows, Action::Shift).has_value() == !number);
				CHECK(Find(rows, Action::Done) && Find(rows, Action::Cancel) && Find(rows, Action::Delete));
			}
		}
	}
	const auto letters = Keys({});
	CHECK(KeyAt(letters, {1, 0}).types == u'q' && KeyAt(Keys({.mode = {.shift = Shift::Once}}), {1, 0}).types == u'Q' && KeyAt(Keys({.mode = {.page = 1}}), {1, 0}).types == u'!');
	CHECK(KeyAt(letters, Home(letters)).types == u'g' && KeyAt(Keys({.number = true}), Home(Keys({.number = true}))).types == u'5');
	CHECK(Keys({.keys = false}).size() == 1 && Keys({.keys = false})[0].size() == 2 && KeyAt(Keys({.keys = false}), Home(Keys({.keys = false}))).action == Action::Done);
	// Every page has its keys at the same places, and a title that takes ASCII alone can be given all of it, and nothing else.
	for (const bool latin: {false, true}) {
		std::u16string all;
		for (const auto& mode: {Mode {}, Mode {.shift = Shift::Once}, Mode {.page = 1}, Mode {.page = 2}}) {
			const auto rows = Keys({.mode = mode, .latin = latin});
			CHECK(rows.size() == letters.size());
			for (size_t r = 0; r < rows.size(); r++) {
				CHECK(rows[r].size() == letters[r].size());
				for (size_t c = 0; c < rows[r].size(); c++) {
					CHECK(rows[r][c].x == letters[r][c].x && rows[r][c].w == letters[r][c].w && rows[r][c].action == letters[r][c].action);
					if (rows[r][c].action == Action::Type) all += rows[r][c].types;
				}
			}
		}
		for (char16_t c = u' '; c <= u'~'; c++) CHECK(all.find(c) != std::u16string::npos);
		CHECK(std::ranges::all_of(all, [](char16_t c) { return c < 0x7f; }) == latin);
	}
	CHECK(Utf8(u'a') == "a" && Utf8(u'\u00a3') == "\xc2\xa3" && Utf8(u'\u20ac') == "\xe2\x82\xac");
	// Shift is for one letter, twice in a row it stays; on the signs it turns the page.
	Mode mode;
	mode.PressShift(5000);
	mode.Typed(u'1');
	CHECK(mode.shift == Shift::Once);
	mode.Typed(u'Q');
	CHECK(mode.shift == Shift::Off);
	mode.PressShift(6000);
	mode.PressShift(6200);
	mode.Typed(u'Q');
	CHECK(mode.shift == Shift::Lock);
	mode.PressShift(6300);
	CHECK(mode.shift == Shift::Off);
	mode.PressShift(7000);
	mode.PressShift(8000);
	CHECK(mode.shift == Shift::Off);
	Mode capital {.shift = Shift::Once}; // as a text begins: one press takes it away
	capital.PressShift(100);
	CHECK(capital.shift == Shift::Off);
	mode.PressSymbols();
	mode.PressShift(9000);
	CHECK(mode.page == 2);
	mode.PressShift(9100);
	CHECK(mode.page == 1);
	mode.PressSymbols();
	CHECK(mode.page == 0 && mode.shift == Shift::Off);

	const std::vector<float> ten(40, 10.0f);
	for (size_t caret = 0; caret <= ten.size(); caret++) {
		const auto one = Seen(ten, caret, 105.0f, 1);
		CHECK(one.size() == 1 && one[0].begin <= caret && caret <= one[0].end && one[0].end - one[0].begin == 10);
		CHECK(caret == ten.size() || one[0].end > caret); // what comes after the caret is seen too
		const auto two = Seen(ten, caret, 105.0f, 2);
		CHECK(!two.empty() && two.size() <= 2 && two.front().begin <= caret && caret <= two.back().end);
	}
	// "ab cdef" in a line of five: the word goes down whole, and the caret before it with it. A word longer than the line is cut.
	const std::vector<bool> blank {false, false, true, false, false, false, false};
	CHECK((Seen(std::vector<float>(7, 10.0f), 3, 50.0f, 2, blank) == std::vector<Line> {{0, 3}, {3, 7}}));
	CHECK((Seen(std::vector<float>(7, 10.0f), 7, 50.0f, 1 + 1, {}) == std::vector<Line> {{0, 5}, {5, 7}}));
	CHECK((Seen(std::vector<float>(7, 10.0f), 7, 30.0f, 3, blank) == std::vector<Line> {{0, 3}, {3, 6}, {6, 7}}));
	// A space at a full line stays there; a word carried down that does not fit with its next letter is cut.
	CHECK((Seen(std::vector<float>(6, 10.0f), 6, 50.0f, 2, {false, false, false, false, false, true}) == std::vector<Line> {{0, 6}}));
	CHECK((Seen({10, 20, 20, 20, 20, 25}, 6, 100.0f, 3, {true}) == std::vector<Line> {{0, 1}, {1, 5}, {5, 6}}));
	CHECK((Seen({10, 0, 10}, 3, 100.0f, 2) == std::vector<Line> {{0, 2}, {2, 3}}));
	CHECK((Seen({10, 0}, 2, 100.0f, 2) == std::vector<Line> {{0, 2}, {2, 2}}));
	CHECK((Seen({}, 0, 100.0f, 2) == std::vector<Line> {{0, 0}}));
	CHECK((Seen({500}, 0, 100.0f, 2) == std::vector<Line> {{0, 1}})); // wider than the field: a line of its own, no endless search
}

// The boxes a title asks for besides its own message (systemOverlay.cpp gives them their words), and the on-screen keyboard.
static void BoxPictures(const char* folder) {
	auto&      io      = ImGui::GetIO();
	const auto picture = [&](int w, int h, const char* name, auto draw) {
		io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
		for (int i = 0; i < 2; i++) {
			ImGui::NewFrame();
			TvOnly::NewFrame();
			draw(vk::Extent2D {static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
			ImGui::Render();
			if (i == 0) MenuPicture textures(1, 1, 0);
		}
		MenuPicture drawn(w, h, IM_COL32(70, 96, 120, 255));
		if (folder != nullptr) CHECK(drawn.Save(std::string(folder) + "/" + name + "-" + std::to_string(w) + ".bmp"));
		return drawn;
	};
	for (const auto& [w, h]: {std::pair {1920, 1080}, std::pair {3840, 2160}, std::pair {1280, 800}}) {
		const auto box = [&](const char* name, const char* title, const char* text) {
			return picture(w, h, name, [&](vk::Extent2D extent) { (void)DrawMessageCard({.title = title, .text = text, .buttons = {"OK"}}, extent); });
		};
		const auto with = box("box-signin", "Sign in to PlayStation Network", "PlayStation Network sign-in is unavailable.");
		CHECK(with.pixels != box("box-plain", "", "PlayStation Network sign-in is unavailable.").pixels);
		(void)box("box-error", "Error", "You are not signed in to PlayStation Network.\nError code: 0x80550006");
		(void)box("box-notice", "System settings not recommended",
		          "The kernel's amdgpu options, GTT size or VRAM share differ from the recommended ones: expect lower performance "
		          "or hangs.\nApply the recommended settings from the README (Requirements) and reboot.");
		const auto keyboard = [&](const char* name, Keyboard::Wanted want, KeyboardCard card, float pw, float ph, Keyboard::At focus) {
			const float k   = static_cast<float>(h) / 1080.0f;
			want.done       = "Search";
			const auto rows = Keyboard::Keys(want);
			card.rows = &rows, card.focus = focus, card.multiline = want.multiline;
			card.width = pw * k, card.height = ph * k, card.scale = k * 0.5f;
			card.x = (static_cast<float>(w) - card.width) * 0.5f, card.y = (static_cast<float>(h) - card.height) * 0.5f;
			const auto drawn = picture(w, h, name, [&](vk::Extent2D) { (void)DrawKeyboardCard(card); });
			// Nothing outside of the place the title gave it, but for the shadow.
			for (int x = 0; x < w; x++) CHECK(drawn.At(static_cast<float>(x), 2.0f) == IM_COL32(70, 96, 120, 255));
			return drawn;
		};
		(void)keyboard("keys", {}, {.title = "Name of the character", .text = u"Traveller", .caret = 9, .count = "9 / 16"}, 793, 528, {1, 4});
		(void)keyboard("keys-empty", {.mode = {.shift = Keyboard::Shift::Once}}, {.title = "Search", .hint = "Type a name", .count = "0 / 32"}, 793, 528, {0, 0});
		(void)keyboard("keys-symbols", {.mode = {.page = 1}}, {.text = u"a+b", .caret = 1, .count = "3 / 99"}, 793, 408, {4, 1});
		(void)keyboard("keys-symbols2", {.mode = {.page = 2}}, {.title = "Name of the character", .text = u"a long name that does not fit into the one line of the field at all", .caret = 30, .count = "66 / 99"}, 793, 528, {3, 0});
		(void)keyboard("keys-caps", {.mode = {.shift = Keyboard::Shift::Lock}}, {.title = "Name of the character", .text = u"TRA", .caret = 3, .count = "3 / 16"}, 793, 528, {2, 4});
		(void)keyboard("keys-lines", {.multiline = true}, {.title = "Message", .text = u"The first line\nand a second one that is a good deal longer than the field is wide, so it goes on below", .caret = 40, .count = "103 / 400"}, 793, 628, {2, 3});
		(void)keyboard("keys-number", {.number = true}, {.title = "Amount", .text = u"120", .caret = 3, .count = "3 / 6"}, 370, 522, {1, 1});
		(void)keyboard("keys-number-small", {.number = true}, {.text = u"120", .caret = 3, .count = "3 / 6"}, 370, 402, {1, 1});
		(void)keyboard("keys-hidden", {.keys = false}, {.title = "Name of the character", .text = u"Traveller", .caret = 9}, 793, 103, {0, 1});
		(void)keyboard("keys-hidden-number", {.number = true, .keys = false}, {.title = "Amount", .text = u"120", .caret = 3}, 370, 102, {0, 1});
		(void)keyboard("keys-hidden-lines", {.keys = false, .multiline = true}, {.title = "Message", .text = u"Two\nlines", .caret = 9}, 793, 203, {0, 1});
		// The mouse finds the key that is drawn there.
		const auto   rows  = Keyboard::Keys({});
		KeyboardCard card {.rows = &rows, .x = 0, .y = 0, .width = 1000, .height = 600, .scale = 0.5f};
		std::optional<Keyboard::At> found;
		io.MousePos = {500.0f, 520.0f};
		(void)picture(w, h, "keys-mouse", [&](vk::Extent2D) { found = DrawKeyboardCard(card); });
		CHECK(found && Keyboard::KeyAt(rows, *found).label == "Space");
		io.MousePos = {0.0f, 0.0f};
		(void)picture(w, h, "keys-mouse", [&](vk::Extent2D) { found = DrawKeyboardCard(card); });
		CHECK(!found);
	}
}
} // namespace Libs::Graphics

int main(int argc, char** argv) {
	Config::Initialize();
	if (argc > 1 && std::strcmp(argv[1], "pointing") == 0) {
		Libs::Graphics::Pointing();
		_exit(0);
	}
	setenv("KYTY_VR_HAND_POSE", "0", 1);
	Libs::Graphics::Menu();
	Libs::Graphics::VrHeadsetRow();
	Libs::Graphics::ConsoleTab();
	Libs::Graphics::KytyLinkRow();
	Libs::Graphics::LinkedDevicesPage();
	Libs::Graphics::NewDevicesRow();
	Libs::Graphics::ShareAndOptions();
	Libs::Graphics::WhoPlays();
	Libs::Graphics::NobodysPad();
	Libs::Graphics::CopyOfAPlayersPad();
	Libs::Graphics::TheWatchersPad();
	Libs::Graphics::PadWithoutTheRight();
	Libs::Graphics::ControllerRows();
	Libs::Graphics::ButtonNames();
	Libs::Graphics::ForTheTvOnly();
	Libs::Graphics::KeyboardKeys();
	Libs::Graphics::Pictures(argc > 1 ? argv[1] : nullptr);
	Libs::Graphics::BoxPictures(argc > 1 ? argv[1] : nullptr);
	std::fflush(stdout);
	CHECK(std::system(("KYTY_VR_HAND_POSE= '" + std::filesystem::read_symlink("/proc/self/exe").string() + "' pointing").c_str()) == 0);
	std::puts("menu headset tests passed");
	std::fflush(stdout);
	_exit(0);
}
