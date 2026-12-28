// Kyty's menu and the headset's controllers: it has them for exactly as long as it is open, from the moment it opens, whoever opens it. And its rows of VR:
// "VR headset", "KytyLink" with its devices, and the controllers' that are not plugged in here. The real gameMenu.cpp;
// what the test does not reach is left without a definition (nativeGpu.cmake).
#include "graphics/presentation/gameMenu.cpp"

#include <ctime>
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
std::string        PadKind(int id) { return id == 7 ? "headset" : "dualsense"; }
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
} // namespace Libs::Controller

static std::vector<Libs::Link::LinkedDevice> g_devices;
static std::string                           g_unpaired;
namespace Libs::Link {
std::vector<LinkedDevice> LinkedDevices() { return g_devices; }
bool                      Unpair(const std::string& id) {
    g_unpaired = id;
    std::erase_if(g_devices, [&id](const auto& d) { return d.id == id; });
    return true;
}
} // namespace Libs::Link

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
VrControllerInput ReadController(int hand) {
	VrControllerInput in;
	in.connected = hand == 1;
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
	V2Page p;
	V2LinkedDeviceRows(p);
	CHECK(p.title == "Linked devices" && p.rows.empty() && p.status.size() == 1 && p.status[0] == "None yet.");
	const auto now = static_cast<int64_t>(std::time(nullptr));
	g_devices      = {{.id = "", .name = "PC", .kind = "Screen", .connected = true, .seen_s = now}, {.id = "aa", .name = "Steam Frame", .kind = "Headset", .connected = false, .seen_s = now - 3 * 86400},
	                  {.id = "bb", .name = "", .kind = "", .connected = false, .seen_s = 0}};
	p              = {};
	V2LinkedDeviceRows(p);
	CHECK(p.rows.size() == 3 && p.status.empty());
	CHECK(p.rows[0].label == "PC" && p.rows[0].detail == "Screen" && p.rows[0].value == "Connected" && !p.rows[0].activate); // (nothing to unpair)
	CHECK(p.rows[1].label == "Steam Frame" && p.rows[1].detail == "Headset" && p.rows[1].value == "Seen 3 days ago" && p.rows[2].label == "No name" && p.rows[2].value == "Not seen");
	p.rows[1].activate();
	CHECK(GetState().page == Page::UnpairAsk && GetState().device == "aa" && g_unpaired.empty());
	p = {};
	V2UnpairAsk(p, GetState().device);
	CHECK(p.title == "Unpair?" && p.header.size() == 1 && p.header[0] == "Steam Frame" && p.prompts.size() == 2);
	V2Back(GetState());
	CHECK(GetState().page == Page::LinkedDevices && g_unpaired.empty());
	p.on_accept();
	CHECK(GetState().page == Page::LinkedDevices && g_unpaired == "aa" && g_devices.size() == 2);
	SetState({});
	g_link = {};
	unsetenv("KYTY_KYTYLINK");
	using Libs::Link::SeenText;
	CHECK(SeenText({.seen_s = now}, now) == "Seen today" && SeenText({.seen_s = now - 86400}, now) == "Seen yesterday" && SeenText({.seen_s = now + 86400}, now) == "Seen today");
}

// A pad that is not plugged in here is a row like others.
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
	CHECK((PadPageRows(7) == R {PadRow::Player, PadRow::Vibration, PadRow::Mapping, PadRow::Back}) && (PadPageRows(99) == R {PadRow::Back}));
	Controller::PadProfiles::g_title = "PPSA00001";
	CHECK((PadPageRows(7) == R {PadRow::Player, PadRow::Scope, PadRow::Vibration, PadRow::Mapping, PadRow::Back}));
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
}
} // namespace Libs::Graphics

int main() {
	Config::Initialize();
	Libs::Graphics::Menu();
	Libs::Graphics::VrHeadsetRow();
	Libs::Graphics::ConsoleTab();
	Libs::Graphics::KytyLinkRow();
	Libs::Graphics::LinkedDevicesPage();
	Libs::Graphics::ControllerRows();
	Libs::Graphics::ButtonNames();
	Libs::Graphics::ForTheTvOnly();
	std::puts("menu headset tests passed");
	std::fflush(stdout);
	_exit(0);
}
