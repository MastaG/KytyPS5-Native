// What Kyty's menu writes for the next start (SaveMenuChoiceNow), across starts and changes during play: a choice that only another one of the player's is in
// the way of stays in the file as it is (I109). The real gameMenu.cpp and the real rules of the rows; the game's run is a stand-in that keeps what it is told,
// and a start is the environment that the run script makes of the file. What the test does not reach is left without a definition (nativeGpu.cmake).
#include "graphics/presentation/gameMenu.cpp"

#include <fstream>
#include <initializer_list>
#include <iterator>
#include <unistd.h>

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("MenuChoicesTests.cpp:%d: failed: %s\n%s", __LINE__, #x, ReadFile().c_str());                  \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static std::filesystem::path g_file;
static std::string           ReadFile() {
    std::ifstream in(g_file);
    return {std::istreambuf_iterator<char>(in), {}};
}

// ---- The game's run ----
static struct Run {
	Picture::Control::Settings     settings;
	Picture::Control::FrameGenMode framegen = Picture::Control::FrameGenMode::Off;
	bool                           profile  = true;
	bool                           on_pssr  = false;
	bool                           hudless  = true;
	std::string                    own_upscaler; // "TAA (game)"; empty: not known
	std::string                    title = "PPSA38500", version = "01.002.001";
	Loader::RenderDrsBounds::Info  bounds;
	int                            sent_output = -1; // to an engine that takes it itself
	std::string                    program;          // MAKO FG's own, on this PC
} g_run;

namespace Picture::Run {
bool         TitleSupported() { return g_run.profile; }
bool         CompositeSdrOnly() { return false; }
bool         GameStretches() { return false; }
std::string  GameUpscalerLabel() { return g_run.own_upscaler; }
bool         FgDynamicOnly() { return false; }
bool         FgHasHudless() { return g_run.hudless; }
bool         PssrRoute() { return g_run.on_pssr; }
bool         UpscalerCanChange() { return true; }
Settings     CurrentSettings() { return g_run.settings; }
void         ApplySettings(const Control::Change& asked) {
    g_run.settings.upscaler = asked.upscaler.value_or(g_run.settings.upscaler);
    g_run.settings.output_h = asked.output_h.value_or(g_run.settings.output_h);
}
bool                          UpscalerLibraryMissing(UpscalerKind) { return false; }
UpscalerKind                  UpscalerStoodInFor() { return UpscalerKind::Game; }
std::pair<uint32_t, uint32_t> OutputSize() { return {3840, 2160}; }
int                           PassLines() { return 0; }
int                           MadeLines() { return 0; }
bool                          OutputUnused() { return false; }
bool                          RenderTableMapped() { return false; }
RenderResolutionInfo          RenderResolutionState() { return {}; }
int                           Sharpen() { return -1; }
int                           Despeckle() { return 1; }
bool                          DespeckleApplies(UpscalerKind) { return false; }
FrameGenMode                  FrameGen() { return g_run.framegen; }
void                          SetFrameGen(FrameGenMode m) { g_run.framegen = m; }
int                           FrameGenCostMiB(FrameGenMode) { return 0; }
Control::MemBudget            MenuBudget(const Control::ImageSettings*) { return {}; }
bool                          UpscalerFitsItsImages() { return true; }
std::string                   Status() { return ""; }
} // namespace Picture::Run

namespace Libs::Graphics {
bool               PresentationHdr() noexcept { return false; }
int                RestartExitCode() { return 0; }
static std::string g_message;
void               NotifySystemMessage(std::string_view title, std::string_view text) { g_message = std::string(title) + "|" + std::string(text); }
static int                    g_overlay_percent = 100;
static OverlayRules::Position g_overlay_at      = OverlayRules::Position::TopLeft;
int                           PerformanceOverlayScale() noexcept { return g_overlay_percent; }
void                          KeepPerformanceOverlay() {}
void                          SetPerformanceOverlayScale(int percent) noexcept { g_overlay_percent = percent; }
OverlayRules::Position        PerformanceOverlayPosition() noexcept { return g_overlay_at; }
void                          SetPerformanceOverlayPosition(OverlayRules::Position position) noexcept { g_overlay_at = position; }
namespace MakoModel {
bool        Available() { return false; }
bool        Installed() { return true; }
std::string HostPath() { return g_run.program; }
Status      Get(What) { return {}; }
} // namespace MakoModel
namespace PostFx {
Range              RangeOf(Value) { return {0, 100, 0, 1}; }
const char*        EnvName(Value) { return "KYTY_POSTFX_NONE"; }
int                Get(Value) { return 0; }
std::string        SaveLines() { return ""; }
} // namespace PostFx
} // namespace Libs::Graphics
namespace Libs::VideoOut {
int      VideoOutFlipRateOverride() { return -1; }
uint32_t VideoOutVblankHz() { return 60; }
int      VideoOutTitleFlipRate() { return -1; }
namespace Vrr {
bool     Active() { return false; }
uint32_t DisplayHz() { return 60; }
} // namespace Vrr
} // namespace Libs::VideoOut
namespace Libs::Controller {
void HoldHeadsetPads(uint32_t, bool) {}
bool HeadsetPadsUsedLast() { return false; }
} // namespace Libs::Controller
namespace Libs::Vr {
bool HeadsetMayCome() { return false; }
bool HeadsetSwitchedOn() { return false; }
} // namespace Libs::Vr
namespace Loader {
bool SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::string_view(name) == "TITLE_ID" ? g_run.title : std::string_view(name) == "APP_VER" ? g_run.version : "A game";
	return true;
}
bool TitleSupportsVr() { return false; }
bool TitleUsesHeadset() { return false; }
namespace TimeStep {
bool Active() { return false; }
} // namespace TimeStep
namespace PadGlyphs {
bool NeedsRestart() { return false; }
} // namespace PadGlyphs
namespace GraphicsSettings {
MenuSnapshot Snapshot() { return {}; }
} // namespace GraphicsSettings
namespace LiveRenderScale {
bool Active() { return false; }
bool Pssr() { return false; }
} // namespace LiveRenderScale
namespace RenderStepTable {
Info State() { return {}; }
} // namespace RenderStepTable
namespace RenderModeTable {
Info State() { return {}; }
} // namespace RenderModeTable
namespace RenderFixedTier {
Info State() { return {}; }
} // namespace RenderFixedTier
namespace RenderDrsBounds {
Info State() { return g_run.bounds; }
void RequestOutput(int height) { g_run.sent_output = height; }
} // namespace RenderDrsBounds
} // namespace Loader

namespace Libs::Graphics {
using IP::FrameGenMode;
using IP::RowKey;
using IP::UpscalerKind;

static void Write(const std::string& text) { std::ofstream(g_file) << text; }
static bool Has(const char* line) { return ("\n" + ReadFile()).find("\n" + std::string(line) + "\n") != std::string::npos; }
static bool HasKey(const char* key) { return ("\n" + ReadFile()).find("\n" + std::string(key) + "=") != std::string::npos; }

// A start with these variables, as the run script gives them for the file that is there. The menu has not been opened.
static void Start(std::initializer_list<std::pair<const char*, const char*>> env) {
	for (const char* name: {"KYTY_UPSCALER", "KYTY_UPSCALE_OUTPUT", "KYTY_IMAGE_SOURCE", "KYTY_FRAMEGEN", "KYTY_MAKO_FG_VARIANT", "KYTY_ENV_FILE_KEYS"}) unsetenv(name);
	setenv("KYTY_MENU_OUTPUT_HLX", "1800,1440,1080", 1);
	const auto value = [&env](const char* name) {
		const auto it = std::find_if(env.begin(), env.end(), [name](const auto& e) { return std::strcmp(e.first, name) == 0; });
		return std::string(it != env.end() ? it->second : "");
	};
	for (const auto& [name, v]: env) setenv(name, v, 1);
	g_next = g_next0 = {};
	g_staged         = {};
	g_keep           = {};
	g_user_set = g_fb_over = 0;
	g_message.clear();
	g_run.settings          = {};
	g_run.settings.upscaler = IP::UpscalerOfKey(value("KYTY_UPSCALER"));
	g_run.settings.output_h = std::atoi(value("KYTY_UPSCALE_OUTPUT").c_str()) % 2160;
	g_run.framegen          = IP::FrameGenOfKey(value("KYTY_FRAMEGEN"));
	g_run.sent_output       = -1;
	MakoVariant::SetCurrent(MakoVariant::FromEnv());
}
static void Open() { SetState({Page::Settings}); }
static void Close() { SetState({}); } // (the file is written)
static int  Shown(RowKey k) {
    const auto im = V2ImageNow();
    return k == RowKey::Upscaler ? static_cast<int>(im.want.upscaler) : k == RowKey::FrameGen ? static_cast<int>(im.want.framegen) : im.plan.Row(k).selected;
}
static void Choose(RowKey k, const char* value) { // with Left / Right
	const int to = IP::OptionIndex(k, value);
	for (int i = 0; Shown(k) != to; i++) {
		CHECK(i < IP::OptionCount(k));
		V2StepImage(k, 1);
	}
}
static void Apply() {
	ApplyStaged({Page::Settings});
	KeepResolve(true);
}
static V2Row Row(RowKey k) {
	V2Page p;
	V2GraphicsRows(p, {Page::Settings});
	const auto it = std::find_if(p.rows.begin(), p.rows.end(), [k](const V2Row& r) { return r.label == IP::RowLabel(k); });
	CHECK(it != p.rows.end());
	return *it;
}

// 1440p with DLSS, the game's own, DLSS again: what the player did.
static void AnotherUpscalerAndBack() {
	Write("KYTY_UPSCALER=hlx_dlss_e\n");
	Start({{"KYTY_UPSCALER", "hlx_dlss_e"}});
	Open();
	Choose(RowKey::Output, "1440");
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALE_OUTPUT=1440") && g_run.settings.output_h == 1440);
	V2MenuOpened();
	Open();
	Choose(RowKey::Upscaler, "game");
	Apply();
	CHECK(Row(RowKey::Output).value == "1440p" && Row(RowKey::Output).greyed && Row(RowKey::Output).desc.find("Doesn't work with Upscaler: Game's own. ") != std::string::npos);
	CHECK(NextStartChanges() == 0); // (it changes nothing of the next start)
	Close();
	CHECK(Has("KYTY_UPSCALER=game") && Has("KYTY_UPSCALE_OUTPUT=1440") && g_message.empty());
	Open();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	CHECK(!Row(RowKey::Output).greyed);
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALE_OUTPUT=1440") && g_run.settings.output_h == 1440 && g_message.empty());

	// With a start in between, and any number of changes to the file meanwhile.
	Write("KYTY_UPSCALER=game\nKYTY_UPSCALE_OUTPUT=1440\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_UPSCALE_OUTPUT", "1440"}});
	for (int i = 0; i < 2; i++) {
		Open();
		SaveMenuChoice();
		CHECK(Row(RowKey::Output).value == "1440p" && Row(RowKey::Output).greyed && V2ImageNow().plan_run.output_h == 2160);
		Close();
		CHECK(Has("KYTY_UPSCALE_OUTPUT=1440") && g_message.empty());
	}
	Open();
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	Close();
	CHECK(g_run.settings.output_h == 1440 && Has("KYTY_UPSCALE_OUTPUT=1440"));
	// A size chosen while the game's own runs is the one that Kyty's starts with.
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_UPSCALE_OUTPUT", "1440"}});
	Open();
	Choose(RowKey::Output, "1800");
	Close();
	CHECK(Has("KYTY_UPSCALE_OUTPUT=1800") && g_message.empty());
	Open();
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	Close();
	CHECK(g_run.settings.output_h == 1800 && Has("KYTY_UPSCALE_OUTPUT=1800"));
}

// The title's own upscaler is said by what it is, where that is known, and what the file gets stays the same.
static void NameOfTheGamesOwn() {
	const std::string general = IP::OptionLabel(RowKey::Upscaler, 0);
	const auto        header  = [] {
        V2Page p;
        V2GraphicsRows(p, {Page::Settings});
        std::string all;
        for (const auto& l: p.header) all += l + "\n";
        return all;
	};
	for (const std::string own: {"", "TAA (game)"}) {
		const std::string name = own.empty() ? general : own;
		g_run.own_upscaler     = own;
		Write("KYTY_UPSCALER=game\n");
		Start({{"KYTY_UPSCALER", "game"}});
		Open();
		CHECK(Row(RowKey::Upscaler).value == name && header().find(" " + name + " ") != std::string::npos);
		Choose(RowKey::Upscaler, "fsr3"); // (chosen and not applied: what runs is named beside it)
		CHECK(Row(RowKey::Upscaler).value == IP::OptionLabel(RowKey::Upscaler, Shown(RowKey::Upscaler)));
		CHECK(Row(RowKey::Upscaler).desc.find("Now: " + name + ". ") != std::string::npos);
		Apply();
		CHECK(header().find(name) == std::string::npos);
		Choose(RowKey::Upscaler, "game");
		CHECK(Row(RowKey::Upscaler).value == name);
		Apply();
		Close();
		CHECK(Has("KYTY_UPSCALER=game") && g_message.empty());
	}
	g_run.own_upscaler.clear();
}

// Where the performance overlay is and how large: for every game, with no line for what is usual.
static void OverlayForEveryGame() {
	const auto file = g_file.parent_path().parent_path() / "env-default";
	const auto text = [&file] {
		std::ifstream in(file);
		return std::string {std::istreambuf_iterator<char>(in), {}};
	};
	const auto row = [](void (*add)(V2Page&)) {
		V2Page p;
		add(p);
		return p.rows.at(0);
	};
	std::ofstream(file) << "KYTY_MENU_PAUSE=0\n";
	auto position = row(V2OverlayPositionRow), scale = row(V2OverlayScaleRow);
	CHECK(position.value == "Top-left" && !position.can_left && position.can_right && scale.value == "100 %" && scale.can_left && scale.can_right);
	position.step(1);
	scale.step(1);
	position = row(V2OverlayPositionRow), scale = row(V2OverlayScaleRow);
	CHECK(position.value == "Top-center" && scale.value == "125 %" && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_center\nKYTY_OVERLAY_SCALE=125\n");
	for (int i = 0; i < 9; i++) row(V2OverlayPositionRow).step(1), row(V2OverlayScaleRow).step(1);
	position = row(V2OverlayPositionRow), scale = row(V2OverlayScaleRow);
	CHECK(position.value == "Bottom-left" && position.can_left && !position.can_right && scale.value == "200 %" && !scale.can_right);
	position.reset();
	scale.reset();
	CHECK(row(V2OverlayPositionRow).value == "Top-left" && row(V2OverlayScaleRow).value == "100 %" && text() == "KYTY_MENU_PAUSE=0\n");
	// The game's own settings file has one: the other games keep theirs.
	setenv("KYTY_EVERY_GAME_OVERRIDDEN", "KYTY_OVERLAY_SCALE", 1);
	row(V2OverlayScaleRow).step(-1);
	row(V2OverlayPositionRow).step(1);
	CHECK(g_overlay_percent == 75 && row(V2OverlayScaleRow).desc.starts_with("This game starts with its own scale") && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_center\n");
	unsetenv("KYTY_EVERY_GAME_OVERRIDDEN");
	std::filesystem::remove(file);
}

static void NoLineStaysNone() {
	Write("KYTY_UPSCALER=hlx_dlss_e\n");
	Start({{"KYTY_UPSCALER", "hlx_dlss_e"}, {"KYTY_UPSCALE_OUTPUT", "1440"}}); // (the title's default)
	for (const char* up: {"game", "hlx_dlss_e"}) {
		Open();
		Choose(RowKey::Upscaler, up);
		Apply();
		Close();
		CHECK(!HasKey("KYTY_UPSCALE_OUTPUT") && !HasKey("KYTY_IMAGE_SOURCE") && !HasKey("KYTY_MAKO_FG_VARIANT") && g_message.empty());
	}
}

// What this title or this PC does not have: as before, with a notice.
static void WhatCannotBeUsed() {
	Write("KYTY_UPSCALER=game\nKYTY_UPSCALE_OUTPUT=1440\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_UPSCALE_OUTPUT", "1440"}});
	setenv("KYTY_MENU_OUTPUT_HLX", "1800", 1);
	Open();
	SaveMenuChoice();
	Close();
	CHECK(!Has("KYTY_UPSCALE_OUTPUT=1440") && g_message == "Not saved for the next start|Upscale to 1440p: Not available for this game");

	Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_FRAMEGEN=mako\nKYTY_MAKO_FG_VARIANT=program\nKYTY_IMAGE_SOURCE=pssr\n");
	Start({{"KYTY_UPSCALER", "hlx_dlss_e"}, {"KYTY_FRAMEGEN", "mako"}, {"KYTY_IMAGE_SOURCE", "pssr"}, {"KYTY_MAKO_FG_VARIANT", "flow"}});
	Open(); // (PSSR is in the way of the program, but it is not there either)
	SaveMenuChoice();
	Close();
	CHECK(!HasKey("KYTY_MAKO_FG_VARIANT") && Has("KYTY_IMAGE_SOURCE=pssr") && g_message.ends_with("Not downloaded yet, 22 MB"));
}

static void ImageSource() {
	Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_IMAGE_SOURCE=pssr\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_IMAGE_SOURCE", "pssr"}}); // (the plugin wrote the other upscaler)
	Open();
	const auto r = Row(RowKey::Source);
	CHECK(r.value == IP::OptionLabel(RowKey::Source, 1) && r.greyed && !Row(RowKey::Upscaler).greyed);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_IMAGE_SOURCE=pssr") && g_message.empty() && NextStartChanges() == 0);
	Open();
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	CHECK(!Row(RowKey::Source).greyed && NextStartChanges() == 1); // (the route is opened at a start)
	Choose(RowKey::Upscaler, "game");
	Apply();
	CHECK(g_run.settings.upscaler == UpscalerKind::Game && g_message.empty() && NextStartChanges() == 0);
	V2StepImage(RowKey::Source, 1); // and it can be taken back
	Close();
	CHECK(Has("KYTY_IMAGE_SOURCE=standard"));
}

// MAKO FG's own program beside the dynamic cadence, and beside PSSR.
static void MakoProgram() {
	g_run.program = "/mako-fg-host";
	Write("KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=mako_dynamic\nKYTY_MAKO_FG_VARIANT=program\nKYTY_MAKO_FG_HUD_MASK=1\n");
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_FRAMEGEN", "mako_dynamic"}, {"KYTY_MAKO_FG_VARIANT", "flow"}});
	Open();
	CHECK(Row(RowKey::MakoVariant).greyed && Row(RowKey::MakoVariant).value == IP::OptionLabel(RowKey::MakoVariant, 2) && NextStartChanges() == 0);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FRAMEGEN=mako_dynamic") && Has("KYTY_MAKO_FG_VARIANT=program") && Has("KYTY_MAKO_FG_HUD_MASK=1") && g_message.empty());

	Write("KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=mako\nKYTY_MAKO_FG_VARIANT=program\nKYTY_IMAGE_SOURCE=pssr\n");
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_FRAMEGEN", "mako"}, {"KYTY_IMAGE_SOURCE", "pssr"}, {"KYTY_MAKO_FG_VARIANT", "flow"}});
	g_run.on_pssr = true;
	Open();
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FRAMEGEN=mako") && Has("KYTY_MAKO_FG_VARIANT=program") && Has("KYTY_IMAGE_SOURCE=pssr") && g_message.empty());
	g_run.on_pssr = false;
	g_run.program.clear();
}

// A title whose engine takes the size itself.
static void SizeOfTheEngine() {
	g_run.bounds.status = 1;
	g_run.bounds.target = true;
	Write("KYTY_UPSCALER=fsr3\nKYTY_UPSCALE_OUTPUT=1440\n");
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_UPSCALE_OUTPUT", "1440"}});
	Open();
	Choose(RowKey::Upscaler, "game");
	Apply();
	g_run.sent_output = -1;
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_UPSCALE_OUTPUT=1440") && g_run.sent_output == -1 && g_message.empty());
	Open();
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALE_OUTPUT=1440") && g_run.sent_output == 1440);
	g_run.bounds = {};
}

// Without a profile Kyty's upscalers run on the PSSR route alone, and MAKO FG's own program only without them: the run script starts without it.
static void WithoutAProfile() {
	g_run.profile = false;
	g_run.program = "/mako-fg-host";
	Write("KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=mako\nKYTY_MAKO_FG_VARIANT=program\nKYTY_IMAGE_SOURCE=standard\n");
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_FRAMEGEN", "off"}, {"KYTY_MAKO_FG_VARIANT", "program"}, {"KYTY_IMAGE_SOURCE", "standard"}});
	g_run.on_pssr = true;
	Open();
	CHECK(Row(RowKey::FrameGen).greyed && Row(RowKey::FrameGen).value == IP::OptionLabel(RowKey::FrameGen, static_cast<int>(FrameGenMode::Mako)) && NextStartChanges() == 0);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FRAMEGEN=mako") && Has("KYTY_MAKO_FG_VARIANT=program") && Has("KYTY_IMAGE_SOURCE=standard") && g_message.empty());
	Open();
	Choose(RowKey::Upscaler, "game"); // (from the next start)
	CHECK(!Row(RowKey::FrameGen).greyed && NextStartChanges() == 2);
	Close();
	CHECK(Has("KYTY_UPSCALER=game") && Has("KYTY_FRAMEGEN=mako"));
	// The game's settings file fixes the row: its value is shown, not the line.
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_FRAMEGEN", "off"}, {"KYTY_ENV_FILE_KEYS", "KYTY_FRAMEGEN"}});
	CHECK(NextStartChoice().framegen.empty());
	g_run.on_pssr = false;
	g_run.profile = true;
	g_run.program.clear();
}
} // namespace Libs::Graphics

// (one title a process: RunningTitle keeps the first)
int main(int argc, char**) {
	Config::Initialize();
	const auto root = std::filesystem::temp_directory_path() / ("kyty-menuchoices-" + std::to_string(::getpid()));
	std::filesystem::create_directories(root / "menu");
	const bool other = argc > 1;
	if (other) g_run.title = "PPSA07631", g_run.version = "01.005.002";
	g_file = root / "menu" / g_run.title;
	setenv("KYTY_MENU_SETTINGS", g_file.c_str(), 1);
	setenv("KYTY_TITLE_PROFILES_DIR", KYTY_TITLE_PROFILES, 1);
	setenv("KYTY_OVERLAY_NEW", "1", 1);
	if (other) {
		Libs::Graphics::WithoutAProfile();
	} else {
		Libs::Graphics::AnotherUpscalerAndBack();
		Libs::Graphics::NameOfTheGamesOwn();
		Libs::Graphics::OverlayForEveryGame();
		Libs::Graphics::NoLineStaysNone();
		Libs::Graphics::WhatCannotBeUsed();
		Libs::Graphics::ImageSource();
		Libs::Graphics::MakoProgram();
		Libs::Graphics::SizeOfTheEngine();
		const int without = std::system(("exec '" + std::filesystem::read_symlink("/proc/self/exe").string() + "' without-a-profile").c_str());
		CHECK(without == 0);
	}
	std::filesystem::remove_all(root);
	std::puts("menu choices tests passed");
	std::fflush(stdout);
	_exit(0);
}
