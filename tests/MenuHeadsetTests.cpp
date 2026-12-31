// Kyty's menu and the headset's controllers: it has them for exactly as long as it is open, from the moment it opens, whoever opens it. And its rows of VR:
// "VR headset", "KytyLink" and the settings of the headset's controllers. The real gameMenu.cpp;
// what the test does not reach is left without a definition (nativeGpu.cmake).
#include "graphics/presentation/gameMenu.cpp"

#include <fstream>
#include <semaphore>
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
} // namespace PadProfiles
} // namespace Libs::Controller

static bool                 g_uses_one = false;
static bool                 g_supports = false;
static bool                 g_plugged  = true;
static Libs::Vr::LinkStatus g_link;
namespace Loader {
bool TitleUsesHeadset() { return g_uses_one; }
bool TitleSupportsVr() { return g_supports; }
} // namespace Loader
namespace Libs::Vr {
LinkStatus OpenXrLinkStatus() { return g_link; }
void       OpenXrSwitch(bool on) { g_plugged = on; }
bool       OpenXrSwitchedOn() { return g_plugged; }
} // namespace Libs::Vr

namespace Libs::Graphics {
// The presenter must be able to leave while even an unchanged plan is still being probed.
static void PlanFile() {
	using namespace std::chrono_literals;
	const auto first  = std::chrono::steady_clock::time_point {} + 1s;
	char       root[] = "/tmp/kyty-menu-plan-XXXXXX";
	CHECK(::mkdtemp(root));
	const std::string path    = std::string(root) + "/plan.json";
	std::string       written = R"({"choice":1,"time":0})";
	std::ofstream(path) << R"({"choice":1,"time":7})";

	unsetenv("KYTY_GAME_MENU_BG_PLAN");
	std::binary_semaphore probing(0), resume(0);
	std::timed_mutex      present;
	std::atomic<int>      choice {1}, calls {0}, writes {0};
	const auto publish = [&](int current) {
		PlanTimer timer;
		PublishPlan(path, written, timer, [&](long long time) {
			if (time != 0) ++writes;
			return R"({"choice":)" + std::to_string(current) + R"(,"time":)" + std::to_string(time) + "}";
		});
	};
	PlanWorker worker([&](bool) {
		const int current = choice.load();
		if (++calls == 1) {
			probing.release();
			CHECK(resume.try_acquire_for(10s));
		}
		publish(current);
	});
	CHECK(!GameMenuOpen());
	worker.Start();
	CHECK(!worker.Tick(first));
	CHECK(!worker.Tick(first + 10s - 1ns));
	std::thread presenter([&] {
		std::lock_guard lock(present);
		CHECK(worker.Tick(first + 10s));
	});
	CHECK(probing.try_acquire_for(5s));
	const bool returned = present.try_lock_for(5s);
	if (returned) present.unlock();
	else resume.release(); // also unblock the reader on a synchronous regression

	presenter.join();
	CHECK(returned);
	CHECK(!worker.Tick(first + 11s));
	for (int i = 2; i <= 4; ++i) {
		choice = i;
		worker.MarkDirty();
		CHECK(worker.Tick(first + 12s));
	}
	CHECK(calls == 1);
	resume.release();
	worker.Stop(); // drain the single outstanding request and join
	worker.Stop();
	CHECK(!worker.Tick(first + 17s));
	CHECK(calls == 2 && writes == 1);
	long long   time  = 0;
	int         value = 0;
	std::string json;
	std::getline(std::ifstream(path), json);
	CHECK(std::sscanf(json.c_str(), R"({"choice":%d,"time":%lld})", &value, &time) == 2 && value == 4 && time > 0);

	// A poll arriving during discovery must not suppress publication. Make the blocked
	// first run produce different content (99) so a stale overwrite fails the assertion.
	int poll_run = 0;
	PlanWorker<std::function<void(bool)>> polling([&](bool) {
		const int my_val = (++poll_run == 1) ? 99 : 5;
		probing.release();
		CHECK(resume.try_acquire_for(10s));
		if (!polling.Superseded()) publish(my_val);
	});
	polling.Start();
	CHECK(!polling.Tick(first));
	CHECK(polling.Tick(first + 10s));
	CHECK(probing.try_acquire_for(5s));
	CHECK(polling.Tick(first + 15s));
	resume.release();
	CHECK(probing.try_acquire_for(5s));
	std::getline(std::ifstream(path), json);
	CHECK(json.starts_with(R"({"choice":99,)") && writes == 2); // second poll still blocked
	resume.release();
	polling.Stop();
	std::getline(std::ifstream(path), json);
	CHECK(json.starts_with(R"({"choice":5,)") && writes == 3);

	// Apply followed immediately by exit: no tick to turn dirty into a request.
	PlanWorker<std::function<void(bool)>> closing([&](bool) {
		if (!closing.Superseded()) publish(choice.load());
	});
	closing.Start();
	choice = 6;
	closing.MarkDirty();
	closing.Stop();
	std::getline(std::ifstream(path), json);
	CHECK(json.starts_with(R"({"choice":6,)") && writes == 4);
	for (const auto& entry: std::filesystem::directory_iterator(root)) {
		const auto name = entry.path().filename().string();
		CHECK(!name.starts_with("plan.json.new"));
	}
	std::filesystem::remove_all(root);

	setenv("KYTY_GAME_MENU_BG_PLAN", "0", 1);
	const auto caller = std::this_thread::get_id();
	int        sync = 0;
	PlanWorker rollback([&](bool) {
		CHECK(std::this_thread::get_id() == caller);
		++sync;
	});
	rollback.Start();
	rollback.MarkDirty();
	CHECK(rollback.Tick(first) && sync == 1);
	CHECK(!rollback.Tick(first + 9s));
	CHECK(rollback.Tick(first + 10s) && sync == 2);
	CHECK(!rollback.Tick(first + 15s - 1ns));
	CHECK(rollback.Tick(first + 15s) && sync == 3);
	rollback.MarkDirty();
	rollback.Stop();
	CHECK(sync == 4);
	unsetenv("KYTY_GAME_MENU_BG_PLAN");
}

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
	const auto start = [](const char* setting, bool vr, const char* link = nullptr, const char* launcher = nullptr) {
		link != nullptr ? setenv("KYTY_VR_LINK", link, 1) : unsetenv("KYTY_VR_LINK");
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

	// It supports VR, nothing is set, KytyLink is off.
	g_uses_one = g_supports = true;
	auto r                  = Row(V2VrHeadsetRow);
	CHECK(r.label == "VR headset" && r.value == "Automatic" && r.can_left && !r.can_right && !r.next);
	CHECK(r.desc == "KytyLink is off." && !waits());
	r.step(-1);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && r.can_right && !r.can_left && !r.next && file() == "off" && says(r, "KytyLink is off.") && !waits());
	CHECK(g_plugged); // (nothing to unplug in this start)

	// The next start with it: the run script says nothing of an Off while KytyLink is off.
	start(nullptr, false);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && says(r, "KytyLink is off.") && !waits());

	// Started with Off, KytyLink on: from the next start.
	start("off", false);
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && r.desc == "In the headset if connected, else on the TV.");
	r.activate();
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Automatic" && r.next && file() == "automatic" && waits());

	// The restart that takes it, with KytyLink on: out and in again while the game runs.
	for (const char* setting: {"automatic", static_cast<const char*>(nullptr)}) {
		setting != nullptr ? write("on") : static_cast<void>(std::filesystem::remove(path)); // ("on": what it was called before)
		start(setting, true, "1");
		r = Row(V2VrHeadsetRow);
		CHECK(r.value == "Automatic" && r.can_left && !r.next && !says(r, "next start") && !says(r, "KytyLink") && !waits());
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
		start(setting, true, "1", "1");
		CHECK(Row(V2VrHeadsetRow).value == "Automatic" && !says(Row(V2VrHeadsetRow), "From the next start") && !waits());
		Row(V2VrHeadsetRow).step(-1);
		r = Row(V2VrHeadsetRow);
		CHECK(!g_plugged && r.value == "Off" && says(r, "From the next start: Automatic.") && waits());
	}

	// Started by hand, without the run script's files: it unplugs all the same.
	unsetenv("KYTY_MENU_SETTINGS");
	start(nullptr, true);
	Row(V2VrHeadsetRow).step(-1);
	CHECK(!g_plugged && Row(V2VrHeadsetRow).value == "Off" && file() == "off");
	start(nullptr, false);
	CHECK(Row(V2VrHeadsetRow).label.empty());
	setenv("KYTY_MENU_SETTINGS", (root / "menu" / "PPSA00001").c_str(), 1);

	// The headset's library in a module of the game only: Off until it is chosen.
	std::filesystem::remove(path);
	g_supports = false;
	start(nullptr, false, "1");
	r = Row(V2VrHeadsetRow);
	CHECK(r.value == "Off" && !r.next && !says(r, "KytyLink") && !waits());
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
	CHECK(named("VR headset") == 0 && named("This game") == 0 && named("TV sound in VR") == 0);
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

static void HeadsetControllersPage() {
	using R = std::vector<PadRow>;
	CHECK((PadPageRows(Controller::HEADSET_PAD_ID) == R {PadRow::StickZone, PadRow::TriggerStart, PadRow::TriggerEnd, PadRow::Back}));
	Controller::PadProfiles::g_title = "PPSA00001";
	CHECK((PadPageRows(Controller::HEADSET_PAD_ID) == R {PadRow::Scope, PadRow::StickZone, PadRow::TriggerStart, PadRow::TriggerEnd, PadRow::Back}));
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
	Libs::Graphics::PlanFile();
	Libs::Graphics::Menu();
	Libs::Graphics::VrHeadsetRow();
	Libs::Graphics::ConsoleTab();
	Libs::Graphics::KytyLinkRow();
	Libs::Graphics::HeadsetControllersPage();
	Libs::Graphics::ButtonNames();
	Libs::Graphics::ForTheTvOnly();
	std::puts("menu headset tests passed");
	std::fflush(stdout);
	_exit(0);
}
