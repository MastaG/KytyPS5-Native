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
static bool g_sense = false;
int         PadList(PadEntry* out, int) {
    out[0] = {.id = 5, .player = 0, .pinned = false, .way = PadEntry::Way::Wireless, .battery = 30, .name = "Here"};
    out[1] = {.id = 6, .player = -1, .pinned = false, .way = PadEntry::Way::App, .battery = 80, .name = "There"};
    out[2] = {.id = 7, .player = 1, .pinned = false, .way = PadEntry::Way::Headset, .battery = -1, .name = "VR controllers"};
    return 3;
}
int  KeyboardPlayerSetting() { return 0; }
bool HasPlayerJoined(int player) { return player < 2; }
bool IsPlayerConnected(int) { return true; }
bool PadsJoin() { return true; }
bool PadVrPortsOpen() { return g_sense; }
void PadUsed(int) {}
int  PadPlayer(int) { return 0; }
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
void NotifySystemMessage(std::string_view title, std::string_view text) { g_message = std::string(title) + "|" + std::string(text); }
} // namespace Libs::Graphics

static bool                 g_uses_one = false;
static bool                 g_supports = false;
static bool                 g_plugged  = true;
static bool                 g_may_come = false; // a headset, from somewhere
static std::string          g_headset;          // the name of the one that is there
static Libs::Vr::LinkStatus g_link;
namespace Loader {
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
	const auto press = [](int id, SDL_GamepadButton button) {
		SDL_Event e {};
		for (const bool down: {true, false}) {
			e.type           = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
			e.gbutton.which  = static_cast<SDL_JoystickID>(id);
			e.gbutton.button = button;
			e.gbutton.down   = down;
			(void)ProcessGameMenuInput(e);
		}
	};
	const auto cross = [&](int id) { press(id, SDL_GAMEPAD_BUTTON_SOUTH); };
	const auto left  = [&](int id) { press(id, SDL_GAMEPAD_BUTTON_DPAD_LEFT); };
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

// A start of its own with KYTY_VR_HAND_POSE=1, which is read once: the row Angle.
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
		TvOnly::TakeOut(*list);
		n[3] = count(seen), n[4] = count(edge), n[5] = count(code);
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
	DrawCodeCard("123456", "Phone", 50.0f, {1920, 1080});
	CHECK(before > 0 && seen(front) > before + 100);
	TvOnly::TakeOut(*front);
	CHECK(seen(front) == before && seen(back) == behind && behind > 0);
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
			if (!g_new.code.empty()) DrawCodeCard(g_new.code, g_new.device, static_cast<float>(h) * 0.05f, extent);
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
	for (const auto& [w, h]: {std::pair {1920, 1080}, std::pair {3840, 2160}, std::pair {1280, 800}}) {
		(void)picture(w, h, {Page::LinkedDevices}, "devices");
		g_new = {.may = May::Allowed};
		(void)picture(w, h, {Page::LinkedDevices}, "devices-allowed");
		g_new = {.unsaved = true};
		(void)picture(w, h, {Page::LinkedDevices}, "devices-unsaved");
		MenuState ask {Page::UnpairAsk};
		ask.device = "cc";
		(void)picture(w, h, ask, "unpair");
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
}
} // namespace Libs::Graphics

int main(int argc, char** argv) {
	Config::Initialize();
	if (argc > 1 && std::strcmp(argv[1], "pointing") == 0) {
		Libs::Graphics::Pointing();
		_exit(0);
	}
	Libs::Graphics::Menu();
	Libs::Graphics::VrHeadsetRow();
	Libs::Graphics::ConsoleTab();
	Libs::Graphics::KytyLinkRow();
	Libs::Graphics::LinkedDevicesPage();
	Libs::Graphics::NewDevicesRow();
	Libs::Graphics::PadWithoutTheRight();
	Libs::Graphics::ControllerRows();
	Libs::Graphics::ButtonNames();
	Libs::Graphics::ForTheTvOnly();
	Libs::Graphics::Pictures(argc > 1 ? argv[1] : nullptr);
	std::fflush(stdout);
	CHECK(std::system(("KYTY_VR_HAND_POSE=1 '" + std::filesystem::read_symlink("/proc/self/exe").string() + "' pointing").c_str()) == 0);
	std::puts("menu headset tests passed");
	std::fflush(stdout);
	_exit(0);
}
