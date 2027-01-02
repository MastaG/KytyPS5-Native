// What Kyty's menu writes for the next start (SaveMenuChoiceNow), across starts and changes during play: a choice that only another one of the player's is in
// the way of stays in the file as it is (I109). The real gameMenu.cpp and the real rules of the rows; the game's run is a stand-in that keeps what it is told,
// and a start is the environment that the run script makes of the file. What the test does not reach is left without a definition (nativeGpu.cmake).
#include <SDL3/SDL.h>
static Uint64 g_ticks = 0; // the menu's clock, in ns
#define SDL_GetTicksNS() g_ticks
#include "graphics/presentation/gameMenu.cpp"

#include "MenuPicture.h"

#include <fstream>
#include <functional>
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
	Picture::Run::PacketSize       packets; // PacketRenderSize
	int                            scene_lines = 0;
	Loader::RenderFixedTier::Info  tier;
	bool                           picks    = false; // Kyty picks the upscaler that he has not chosen: `pick`
	Picture::Control::UpscalerKind chosen   = Picture::Control::UpscalerKind::Game, pick = Picture::Control::UpscalerKind::Fsr3;
	int                            tried    = 0; // TryUpscalerAgain
	std::string                    again;        // QssrAgain
	Picture::Control::UpscalerKind switched_off = Picture::Control::UpscalerKind::Game; // his choice, which a switch holds back: the game's own runs
	bool                           hudless  = true;
	std::string                    own_upscaler; // "TAA (game)"; empty: not known
	std::string                    title = "PPSA38500", version = "01.002.001";
	Loader::RenderDrsBounds::Info  bounds;
	Loader::RenderModeTable::Info  modes;
	Loader::GraphicsSettings::MenuSnapshot graphics;
	int                            sent_output = -1; // to an engine that takes it itself
	std::string                    program;          // MAKO FG's own, on this PC
	bool                           xefg_loads = false;
	int                            xefg_started = 0;
	std::string                    xefg_folder;
	Libs::Graphics::MakoModel::Status xefg;
	bool                           no_dlss   = false; // HLX DLSS is not built here
	int                            restart   = 0;     // RestartExitCode
	int                            restarted = 0;
	bool                           afar      = false; // a device of KytyLink's sees the title
	int                            flip = -1;        // VideoOutFlipRateOverride
	Libs::VideoOut::Vrr::Unlocked  unlocked = Libs::VideoOut::Vrr::Unlocked::Screen;
	uint32_t                       vblanks = 60, pictures = 60, screen = 60;
	bool                           keeps_speed = false;
	bool                           hdr = false, tone_table = false;
	Picture::Control::ToneCurve    tone_curve = Picture::Control::ToneCurve::Game;
} g_run;

namespace Picture::Run {
bool         TitleSupported() { return g_run.profile; }
bool         CompositeSdrOnly() { return false; }
bool         GameStretches() { return false; }
Picture::Control::OwnMade GameMade() { return {}; }
std::string  GameUpscalerLabel() { return g_run.own_upscaler; }
bool         FgDynamicOnly() { return false; }
bool         FgHasHudless() { return g_run.hudless; }
bool         PssrRoute() { return g_run.on_pssr; }
bool         UpscalerCanChange() { return true; }
Settings     CurrentSettings() { return g_run.settings; }
void         ClearRefusal() {}
void         ApplySettings(const Control::Change& asked) {
    if (asked.upscaler) g_run.switched_off = UpscalerKind::Game;
    if (g_run.picks && asked.upscaler) {
        g_run.chosen            = *asked.upscaler;
        g_run.settings.upscaler = g_run.chosen != UpscalerKind::Game ? g_run.chosen : g_run.pick;
    } else {
        g_run.settings.upscaler = asked.upscaler.value_or(g_run.settings.upscaler);
    }
    g_run.settings.output_h = asked.output_h.value_or(g_run.settings.output_h);
}
bool                          UpscalerLibraryMissing(UpscalerKind u) { return g_run.no_dlss && u == UpscalerKind::HlxDlss; }
UpscalerKind                  ChosenUpscaler() { return g_run.switched_off != UpscalerKind::Game ? g_run.switched_off : g_run.picks ? g_run.chosen : g_run.settings.upscaler; }
UpscalerKind                  KeptUpscaler() { return g_run.switched_off != UpscalerKind::Game ? g_run.switched_off : ChosenUpscaler(); }
bool                          PicksUpscaler() { return g_run.picks; }
void                          TryUpscalerAgain() { g_run.tried++; }
std::string                   QssrAgain() { return g_run.again; }
InFrameOffer                  UpscalerInFrame() { return {.on = g_run.picks, .copy = g_run.picks ? Control::Cause {} : Control::Cause {Control::Because::StillATest, "KYTY_QSSR=1"}}; }
std::pair<uint32_t, uint32_t> OutputSize() { return {3840, 2160}; }
int                           PassLines() { return 0; }
int                           MadeLines() { return 0; }
int                           SceneLines() { return g_run.scene_lines; }
bool                          OutputUnused() { return false; }
PacketSize                    PacketRenderSize() { return g_run.packets; }
bool                          RenderTableMapped() { return false; }
bool                          RenderTableOutOfReach() { return false; }
RenderResolutionInfo          RenderResolutionState() { return {}; }
int                           Sharpen() { return -1; }
int                           Despeckle() { return 1; }
bool                          DespeckleApplies(UpscalerKind) { return false; }
bool                          GameSharpens() { return false; }
Control::ToneCurve            ToneCurveChosen() { return g_run.tone_curve; }
void                          SetToneCurve(Control::ToneCurve curve) { g_run.tone_curve = curve; }
bool                          ToneCurveOffered() { return g_run.tone_table; }
FrameGenMode                  FrameGen() { return g_run.framegen; }
void                          SetFrameGen(FrameGenMode m) { g_run.framegen = m; }
int                           FrameGenCostMiB(FrameGenMode) { return 0; }
Control::MemBudget            MenuBudget(const Control::ImageSettings*) { return {}; }
bool                          UpscalerFitsItsImages() { return true; }
std::string                   Status() { return ""; }
} // namespace Picture::Run

namespace Libs::Link {
std::vector<LinkedDevice> LinkedDevices() { return {{.id = "a", .name = "Phone", .connected = g_run.afar}}; }
} // namespace Libs::Link

namespace Libs::Graphics {
bool               PresentationHdr() noexcept { return g_run.hdr; }
int                RestartExitCode() { return g_run.restart; }
void               MarkUserRestart() { g_run.restarted++; }
static std::string g_message;
static int         g_messages = 0;
void               NotifySystemMessage(std::string_view title, std::string_view text) { g_message = std::string(title) + "|" + std::string(text), g_messages++; }
static int                    g_overlay_percent = 100;
static OverlayRules::Position g_overlay_at      = OverlayRules::Position::TopLeft;
int                           PerformanceOverlayScale() noexcept { return g_overlay_percent; }
void                          KeepPerformanceOverlay() {}
static bool                   g_overlay_vr = false; // in a headset
bool                          PerformanceOverlayInHeadset() noexcept { return g_overlay_vr; }
void                          PerformanceOverlayLevelAsOnTv() {}
void                          PerformanceOverlayScaleAsOnTv() noexcept { g_overlay_percent = 100; }
void                          SetPerformanceOverlayScale(int percent) noexcept { g_overlay_percent = percent; }
OverlayRules::Position        PerformanceOverlayPosition() noexcept { return g_overlay_at; }
void                          SetPerformanceOverlayPosition(OverlayRules::Position position) noexcept { g_overlay_at = position; }
static std::optional<OverlayRules::Position> g_overlay_vr_at, g_overlay_vr_pad_at;
std::optional<OverlayRules::Position> PerformanceOverlayVrPosition(bool hands) noexcept { return hands || !g_overlay_vr_at || !OverlayRules::OnArm(*g_overlay_vr_at) ? g_overlay_vr_at : g_overlay_vr_pad_at; }
void                          SetPerformanceOverlayVrPosition(std::optional<OverlayRules::Position> position, bool hands) noexcept { (hands || !g_overlay_vr_at || !OverlayRules::OnArm(*g_overlay_vr_at) ? g_overlay_vr_at : g_overlay_vr_pad_at) = position; }
namespace MakoModel {
bool        Available(What w) { return w == What::Xefg && g_run.xefg_loads; }
bool        Installed() { return true; }
bool        Running() { return g_run.xefg.job == Job::Running; }
std::string HostPath() { return g_run.program; }
std::string XefgFolder() { return g_run.xefg_folder; }
Status      Get(What w) { return w == What::Xefg ? g_run.xefg : Status {}; }
bool        Start(What w) {
    CHECK(w == What::Xefg && !Running());
    g_run.xefg_started++;
    g_run.xefg = {.job = Job::Running, .done = 7, .total = 28, .file = "libxess_fg.dll", .here = true};
    return true;
}
bool Cancel() {
    g_run.xefg = {.job = Job::Failed, .text = "cancelled: nothing changed", .here = true};
    return true;
}
} // namespace MakoModel
namespace DeckyBundle {
bool Available() { return false; }
} // namespace DeckyBundle
namespace PostFx {
Range              RangeOf(Value) { return {0, 100, 0, 1}; }
const char*        EnvName(Value) { return "KYTY_POSTFX_NONE"; }
int                Get(Value) { return 0; }
std::string        SaveLines() { return ""; }
} // namespace PostFx
} // namespace Libs::Graphics
namespace Libs::VideoOut {
int      VideoOutFlipRateOverride() { return g_run.flip; }
void     VideoOutSetFlipRateOverride(int rate) { g_run.flip = rate; }
uint32_t VideoOutVblankHz() { return g_run.vblanks; }
int      VideoOutTitleFlipRate() { return -1; }
Vrr::Unlocked VideoOutUnlocked() { return g_run.unlocked; }
namespace Vrr {
bool     Active() { return g_run.screen >= 119; }
uint32_t DisplayHz() { return g_run.screen; }
double   PictureHz() { return g_run.pictures; }
} // namespace Vrr
} // namespace Libs::VideoOut
namespace Libs::Controller {
void HoldHeadsetPads(uint32_t, bool) {}
bool HeadsetPadsUsedLast() { return false; }
static bool g_sense = true;
bool        PadVrPortsOpen() { return g_sense; }
} // namespace Libs::Controller
namespace Libs::Vr {
bool HeadsetMayCome() { return false; }
static bool g_headset_on = false;
bool        HeadsetSwitchedOn() { return g_headset_on; }
} // namespace Libs::Vr
namespace Loader {
bool SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::string_view(name) == "TITLE_ID" ? g_run.title : std::string_view(name) == "APP_VER" ? g_run.version : "A game";
	return true;
}
bool TitleSupportsVr() { return false; }
bool TitleUsesHeadset() { return false; }
namespace TimeStep {
bool Active() { return g_run.keeps_speed; }
} // namespace TimeStep
namespace PadGlyphs {
bool NeedsRestart() { return false; }
} // namespace PadGlyphs
namespace GraphicsSettings {
MenuSnapshot Snapshot() { return g_run.graphics; }
} // namespace GraphicsSettings
namespace LiveRenderScale {
bool Active() { return false; }
bool Pssr() { return false; }
} // namespace LiveRenderScale
namespace RenderStepTable {
Info State() { return {}; }
} // namespace RenderStepTable
namespace RenderModeTable {
Info State() { return g_run.modes; }
void Request(int /*kind*/, int /*value*/) {}
} // namespace RenderModeTable
namespace GamePatch {
std::string TakeNotice() { return {}; }
std::string TakeUnread() { return {}; }
} // namespace GamePatch
namespace RenderFixedTier {
Info State() { return g_run.tier; }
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
	for (const char* name: {"KYTY_UPSCALER", "KYTY_UPSCALE_OUTPUT", "KYTY_IMAGE_SOURCE", "KYTY_FRAMEGEN", "KYTY_MAKO_FG_VARIANT", "KYTY_ENV_FILE_KEYS", "KYTY_HLX_BACKEND", "KYTY_MENU_DLSS_SETUP", "KYTY_MENU_HLX_VULKAN", "KYTY_FALLBACKS"}) unsetenv(name);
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
	g_source_chosen        = false;
	g_setup_asked = g_setup_told[0] = g_setup_told[1] = false;
	g_setup_counts = g_restart_seen = 0;
	StartFallbacks() = IP::ParseFallbacks(value("KYTY_FALLBACKS").c_str());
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
	CHECK(Row(RowKey::Output).value == "1440p" && Row(RowKey::Output).greyed && Row(RowKey::Output).desc.find("Not with Upscaler: Game. ") != std::string::npos);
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
		CHECK(Row(RowKey::Upscaler).value == name && header().find(" " + (own.empty() ? "game's upscaler" : own) + " ") != std::string::npos);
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
	// In a headset the same row is another value: it starts where the TV has it, and has the hands and the sleeves. Each of the two stays as it is while the other is chosen.
	const auto at = [&] { return row(V2OverlayPositionRow); };
	at().step(1); // (the TV: top-center)
	Vr::g_headset_app = Vr::HeadsetApp::ForArm;
	CHECK(at().desc == "Where on the screen the overlay is."); // (the headset is switched off in Kyty)
	Vr::g_headset_on = true;
	CHECK(at().value == "Top-center" && at().desc.find("where the TV has it") != std::string::npos);
	for (int i = 0; i < 20; i++) at().step(1);
	position = at();
	CHECK(position.value == "Right sleeve" && !position.can_right && position.desc.find("watch") != std::string::npos && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_center\nKYTY_OVERLAY_POSITION_VR=right_sleeve\n");
	// The scale as well: what is chosen in the headset is the headset's.
	g_overlay_vr = true;
	const std::string before_scale = text();
	row(V2OverlayScaleRow).step(1);
	CHECK(row(V2OverlayScaleRow).value == "125 %" && row(V2OverlayScaleRow).desc.find("TV keeps its own") != std::string::npos && text() == before_scale + "KYTY_OVERLAY_SCALE_VR=125\n");
	row(V2OverlayScaleRow).step(-1);
	CHECK(text() == before_scale + "KYTY_OVERLAY_SCALE_VR=100\n"); // (chosen, and not the TV's)
	row(V2OverlayScaleRow).reset();
	CHECK(text() == before_scale);
	g_overlay_vr = false;
	// A game that has the controllers as a pad: the corners and edges only, and what is chosen there is for such games.
	Libs::Controller::g_sense = false;
	CHECK(at().value == "Top-center" && at().desc.find("does not use VR controllers") != std::string::npos);
	for (int i = 0; i < 9; i++) at().step(1);
	CHECK(at().value == "Bottom-left" && !at().can_right && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_center\nKYTY_OVERLAY_POSITION_VR=right_sleeve\nKYTY_OVERLAY_POSITION_VR_PAD=bottom_left\n");
	Libs::Controller::g_sense = true;
	CHECK(at().value == "Right sleeve");
	Libs::Controller::g_sense = false;
	at().reset();
	CHECK(at().value == "Top-center" && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_center\nKYTY_OVERLAY_POSITION_VR=right_sleeve\n");
	Libs::Controller::g_sense = true;
	Vr::g_headset_app = Vr::HeadsetApp::None;
	CHECK(row(V2OverlayScaleRow).desc.starts_with("The overlay's size."));
	CHECK(at().value == "Top-center" && at().desc == "Where on the screen the overlay is.");
	at().step(1);
	CHECK(at().value == "Top-right" && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION_VR=right_sleeve\nKYTY_OVERLAY_POSITION=top_right\n");
	// An app that is too old for an arm: the row says so, and a step leads to what it has.
	Vr::g_headset_app = Vr::HeadsetApp::InView;
	CHECK(at().value == "Right sleeve" && at().greyed && !at().can_right && at().desc.find("too old") != std::string::npos);
	at().step(-1);
	CHECK(at().value == "Bottom-left" && !at().greyed && !at().can_right && at().desc.find("newer KytyLink") != std::string::npos);
	for (int i = 0; i < 9; i++) at().step(-1);
	CHECK(at().value == "Top-left" && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_right\nKYTY_OVERLAY_POSITION_VR=top_left\n"); // (the headset's own, and not none)
	at().reset();
	CHECK(at().value == "Top-right" && text() == "KYTY_MENU_PAUSE=0\nKYTY_OVERLAY_POSITION=top_right\n");
	Vr::g_headset_app = Vr::HeadsetApp::None;
	Vr::g_headset_on  = false;
	at().reset();
	CHECK(text() == "KYTY_MENU_PAUSE=0\n");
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
	CHECK(!Has("KYTY_UPSCALE_OUTPUT=1440") && g_message == "Not saved|Upscale to 1440p: Not in this game");

	Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_FRAMEGEN=mako\nKYTY_MAKO_FG_VARIANT=program\nKYTY_IMAGE_SOURCE=pssr\n");
	Start({{"KYTY_UPSCALER", "hlx_dlss_e"}, {"KYTY_FRAMEGEN", "mako"}, {"KYTY_IMAGE_SOURCE", "pssr"}, {"KYTY_MAKO_FG_VARIANT", "flow"}});
	Open(); // (PSSR is in the way of the program, but it is not there either)
	SaveMenuChoice();
	Close();
	CHECK(!HasKey("KYTY_MAKO_FG_VARIANT") && Has("KYTY_IMAGE_SOURCE=pssr") && g_message.ends_with("Not downloaded (22 MB)"));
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
static void SavedPercentage() {
	// A percentage of a menu file from before the table shows as a height. The file keeps it whatever else is changed: the height can go by the game's mode of
	// the moment. A height that the player chooses takes its place.
	g_run.modes = {.decided = true, .status = 1, .base_h = 1440, .max_h = 2160, .two_modes = true};
	Write("KYTY_UPSCALER=game\nKYTY_RENDER_RESOLUTION=scale:67\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_RENDER_RESOLUTION", "scale:67"}});
	Open();
	SaveMenuChoice();
	CHECK(RrShownChoice(RrViewNow()).c == (RR::Choice {RR::Kind::Fixed, 936}));
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	Close();
	CHECK(Has("KYTY_RENDER_RESOLUTION=scale:67") && !Has("KYTY_RENDER_RESOLUTION=fixed:936"));
	Open();
	StepRenderResolution(UpItemRenderValue, 1);
	Close();
	CHECK(Has("KYTY_RENDER_RESOLUTION=fixed:1008") && !Has("KYTY_RENDER_RESOLUTION=scale:67"));
	unsetenv("KYTY_RENDER_RESOLUTION");
	g_run.modes = {};
}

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
// Every key has one line, however often the file is written.
static void OneLineAKey() {
	Write("KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=mako\nKYTY_MAKO_FG_HUD_MASK=0\nKYTY_HELIXSR_FG_SIZE=full\n");
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_FRAMEGEN", "mako"}});
	for (int i = 0; i < 3; i++) SaveMenuChoice();
	std::ifstream file(g_file);
	int           sizes = 0, masks = 0;
	for (std::string line; std::getline(file, line);) {
		sizes += line == "KYTY_HELIXSR_FG_SIZE=full" ? 1 : 0;
		masks += line == "KYTY_MAKO_FG_HUD_MASK=0" ? 1 : 0;
	}
	CHECK(sizes == 1 && masks == 1);
}

// What stopped for good is set back to Off, and that is saved (G66). What was in the way of the frames so far is no fault of the choice: it stays, in the file too.
static void WhatStopped() {
	const std::string name = IP::FrameGenName(FrameGenMode::Fsr3);
	for (const bool keeps: {true, false}) {
		Write("KYTY_FRAMEGEN=fsr3\n");
		Start({{"KYTY_FRAMEGEN", "fsr3"}});
		const auto said = FallbackSetBack(IP::AsFallback("framegen", {.asked = name, .runs = IP::RunsAs(FrameGenMode::Off), .why = {IP::Because::GameGuides}, .keeps = keeps}));
		CHECK(said.size() == 1 && said[0] == (keeps ? "Stays set to " + name + "." : std::string("Now set to Off.")));
		CHECK(g_run.framegen == (keeps ? FrameGenMode::Fsr3 : FrameGenMode::Off));
		Open();
		Close();
		CHECK(Has("KYTY_FRAMEGEN=fsr3") == keeps && Has("KYTY_FRAMEGEN=off") == !keeps);
	}
	// How to try again what failed: where the row was set back, and where it stays because what runs is none of its options.
	Write("KYTY_FRAMEGEN=fsr3\nKYTY_UPSCALER=fsr3\n");
	Start({{"KYTY_FRAMEGEN", "fsr3"}, {"KYTY_UPSCALER", "fsr3"}});
	const auto said = [](const char* row, const std::string& asked, const IP::Runs& runs, IP::Because why) { return FallbackSetBack(IP::AsFallback(row, {.asked = asked, .runs = runs, .why = {why}})); };
	const std::string up = IP::UpscalerName(UpscalerKind::Fsr3);
	CHECK(said("framegen", name, IP::RunsAs(FrameGenMode::Off), IP::Because::NoStart) == std::vector<std::string> {"Now set to Off. To retry, choose " + name + " again."});
	CHECK(said("upscaler", up, {"plain", "Plain scaling (softer)"}, IP::Because::Stopped) == std::vector<std::string> {"Stays set to " + up + ". To retry, choose another first."});
}

// Frame generation's pauses that come and go: one short message for each cause in a run, and again when the player chooses the mode anew.
static void WhatPauses() {
	Write("KYTY_FRAMEGEN=fsr3\n");
	Start({{"KYTY_FRAMEGEN", "fsr3"}});
	const std::string name = IP::FrameGenName(FrameGenMode::Fsr3);
	const auto        play = [](double seconds) { // the menu's tick, twenty a second
		for (int i = 0; i < static_cast<int>(seconds * 20); i++) g_ticks += 50000000, FallbackNoticeTick();
	};
	const auto pause = [&](Picture::FrameGen::Unfit what) {
		IP::ReportFallback("framegen_pause", {.asked = name, .why = {IP::BecauseOf(TroubleOf(what))}, .state = IP::FallbackState::Paused});
	};
	const auto comes_and_goes = [&](int times, std::initializer_list<Picture::FrameGen::Unfit> causes) {
		for (int i = 0; i < times; i++) {
			for (const auto what: causes) {
				pause(what);
				play(3);
				IP::ClearFallback("framegen_pause");
				play(1);
			}
		}
	};
	using Picture::FrameGen::Unfit;
	play(1);
	g_messages = 0;
	pause(Unfit::TooSlow);
	play(1.5);
	IP::ClearFallback("framegen_pause"); // (not for so short a time)
	play(1);
	CHECK(g_messages == 0);
	comes_and_goes(20, {Unfit::TooSlow});
	CHECK(g_messages == 1 && g_message == "Frame generation paused|Too slow");
	comes_and_goes(20, {Unfit::TooSlow, Unfit::Guides});
	CHECK(g_messages == 2 && g_message == "Frame generation paused|Can't use scene");
	CHECK(GetState().page == Page::Closed); // and no dialog
	Open();
	Choose(RowKey::FrameGen, "off");
	Apply();
	Choose(RowKey::FrameGen, "fsr3");
	Apply();
	Close();
	play(1);
	g_messages = 0;
	comes_and_goes(20, {Unfit::TooSlow, Unfit::Guides});
	CHECK(g_messages == 2);
}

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

// The player's word that QSSR may run after a bad end stays in the file for as long as it counts, whichever row is saved, and goes with it.
static void Again() {
	const std::string line = "KYTY_QSSR_AGAIN=2026-01-02T03:04:05Z";
	Write("KYTY_UPSCALER=qssr\n" + line + "\n");
	Start({{"KYTY_UPSCALER", "qssr"}});
	g_run.settings.upscaler = UpscalerKind::Qssr;
	g_run.again             = "2026-01-02T03:04:05Z";
	SaveMenuChoice();
	CHECK(Has(line.c_str()));
	g_run.again.clear();
	SaveMenuChoice();
	CHECK(!HasKey("KYTY_QSSR_AGAIN") && Has("KYTY_UPSCALER=qssr"));
	g_run.again = "2026-01-02T03:04:05Z"; // (pressed here)
	V2TryUpscalerAgain("QSSR");
	CHECK(Has(line.c_str()));
	g_run.again.clear();
}

// QSSR is chosen, and its switch is off since: the game's own runs. The row shows the choice, greyed with the reason, and it stays in the file until he takes another.
static void SwitchedOff() {
	Write("KYTY_UPSCALER=qssr\n");
	Start({{"KYTY_UPSCALER", "qssr"}});
	g_run.settings.upscaler = UpscalerKind::Game, g_run.switched_off = UpscalerKind::Qssr;
	Open();
	const auto r = Row(RowKey::Upscaler);
	CHECK(r.value == IP::UpscalerName(UpscalerKind::Qssr) && r.greyed && r.desc.find("It is still a test. KYTY_QSSR=1") != std::string::npos);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_UPSCALER=qssr") && g_message.empty());
	Open();
	Choose(RowKey::Upscaler, "game");
	ApplyStaged({Page::Settings});
	KeepResolve(true);
	CHECK(V2Opt(V2ImageNow().plan, RowKey::Upscaler, IP::OptionIndex(RowKey::Upscaler, "qssr")).hidden);
	// The row goes on past the one that is not offered, and its arrows end at its first and last entry.
	CHECK(!Row(RowKey::Upscaler).can_left && Row(RowKey::Upscaler).can_right);
	V2StepImage(RowKey::Upscaler, 1);
	CHECK(Row(RowKey::Upscaler).value == IP::UpscalerName(UpscalerKind::Fsr3) && Row(RowKey::Upscaler).can_left);
	V2StepImage(RowKey::Upscaler, -1);
	CHECK(Row(RowKey::Upscaler).value == IP::UpscalerName(UpscalerKind::Game));
	Close();
	CHECK(Has("KYTY_UPSCALER=game"));
	for (const auto last: {UpscalerKind::HlxFull, UpscalerKind::HlxDlss}) {
		g_run.settings.upscaler = last;
		Open();
		CHECK(Row(RowKey::Upscaler).can_left && Row(RowKey::Upscaler).can_right == (last != UpscalerKind::HlxDlss));
		Close();
	}
	g_run.settings.upscaler = UpscalerKind::Game;
}

// Where Kyty picks the upscaler, its pick is never written as the player's choice, whatever is changed and saved. His own is, whatever runs in its place.
static void KytysPick() {
	const auto start = [](const char* text, UpscalerKind chosen, UpscalerKind runs) {
		Write(text);
		Start({{"KYTY_IMAGE_SOURCE", "pssr"}});
		g_run.chosen = chosen, g_run.pick = UpscalerKind::Fsr3, g_run.settings.upscaler = runs;
		g_run.tried = 0;
		V2MenuOpened();
		Open();
	};
	setenv("KYTY_QSSR", "1", 1);
	g_run.picks = g_run.on_pssr = true;
	// He has chosen none, and changes something else.
	start("KYTY_IMAGE_SOURCE=pssr\n", UpscalerKind::Game, UpscalerKind::Fsr3);
	auto r = Row(RowKey::Upscaler);
	CHECK(r.value == IP::UpscalerName(UpscalerKind::Fsr3) && !r.greyed && !r.staged && r.desc.find("Kyty's pick") != std::string::npos && r.state.empty());
	Choose(RowKey::Output, "1440");
	Apply();
	Close();
	CHECK(!HasKey("KYTY_UPSCALER") && Has("KYTY_UPSCALE_OUTPUT=1440") && g_message.empty());
	// He tries another and lets it go again: still none.
	Open();
	Choose(RowKey::Upscaler, "hlx_fsr4");
	ApplyStaged({Page::Settings});
	CHECK(g_run.chosen == UpscalerKind::Hlx);
	KeepResolve(false);
	Close();
	CHECK(g_run.chosen == UpscalerKind::Game && g_run.settings.upscaler == UpscalerKind::Fsr3 && !HasKey("KYTY_UPSCALER"));
	// He keeps it. Then the row's default, by Triangle: none again, and the line goes.
	Open();
	Choose(RowKey::Upscaler, "hlx_fsr4");
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_fsr4") && Row(RowKey::Upscaler).desc.find("Kyty's pick") == std::string::npos);
	Open();
	Row(RowKey::Upscaler).reset();
	Close();
	CHECK(g_run.chosen == UpscalerKind::Game && !HasKey("KYTY_UPSCALER"));
	// His choice does not run: it stays in the row and in the file.
	start("KYTY_UPSCALER=hlx_fsr4\nKYTY_IMAGE_SOURCE=pssr\n", UpscalerKind::Hlx, UpscalerKind::Fsr3);
	CHECK(Row(RowKey::Upscaler).value == IP::UpscalerName(UpscalerKind::Hlx));
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_fsr4") && Has("KYTY_IMAGE_SOURCE=pssr"));

	// It waits for memory, and another one runs meanwhile: the row says so, and no dialog comes for it.
	IP::ReportFallback("upscaler", {.asked = IP::UpscalerName(UpscalerKind::Hlx), .runs = IP::RunsAs(UpscalerKind::Fsr3), .why = {IP::Because::Memory}, .keeps = true});
	for (int i = 0; i < 100; i++) g_ticks += 50000000, FallbackNoticeTick();
	CHECK(GetState().page == Page::Closed && Row(RowKey::Upscaler).desc.find("It waits for free memory") != std::string::npos);
	IP::ClearFallback("upscaler");

	// It has failed: one dialog, with OK first. The row has the same press.
	const auto fails = [](UpscalerKind asked, IP::Because why) {
		IP::ReportFallback("upscaler", {.asked = IP::UpscalerName(asked), .runs = IP::RunsAs(UpscalerKind::Fsr3), .why = {why}, .keeps = true});
		for (int i = 0; i < 60 && GetState().page != Page::FallbackAsk; i++) g_ticks += 50000000, FallbackNoticeTick();
	};
	Open();
	fails(UpscalerKind::Hlx, IP::Because::Stopped);
	auto p = V2Build(GetState());
	CHECK(GetState().page == Page::FallbackAsk && p.rows.size() == 2 && p.rows[0].label == "OK" && p.rows[1].label == "Try again"); // (FSR 3.1 runs already)
	CHECK(p.title == "Upscaler: FSR 3.1.6 (Kyty)" && std::find(p.header.begin(), p.header.end(), "Stays set to HLX FSR 4.1.2 Lite.") != p.header.end());
	p.rows[1].activate(); // (still meant for the game)
	CHECK(g_run.tried == 0 && GetState().page == Page::FallbackAsk);
	g_ticks += 500000000;
	p.rows[1].activate();
	CHECK(g_run.tried == 1 && GetState().page == Page::Settings && g_run.chosen == UpscalerKind::Hlx);
	fails(UpscalerKind::Hlx, IP::Because::Stopped); // (news again, for he has asked for it)
	CHECK(GetState().page == Page::FallbackAsk);
	g_ticks += 500000000;
	V2Build(GetState()).rows[0].activate();
	r = Row(RowKey::Upscaler);
	CHECK(r.desc.find("Cross: try again. ") != std::string::npos);
	r.activate();
	CHECK(g_run.tried == 2 && g_run.chosen == UpscalerKind::Hlx);
	fails(UpscalerKind::Hlx, IP::Because::Stopped);
	g_ticks += 500000000;
	g_run.settings.upscaler = UpscalerKind::Hlx; // (nothing runs in its place yet)
	p = V2Build(GetState());
	CHECK(p.rows.size() == 3 && p.rows[2].label == "Use FSR 3.1");
	p.rows[2].activate();
	Close();
	CHECK(g_run.chosen == UpscalerKind::Fsr3 && Has("KYTY_UPSCALER=fsr3"));
	IP::ClearFallback("upscaler");

	// Kyty's own pick after a run that did not end in order: nothing is said to be set to it.
	start("KYTY_IMAGE_SOURCE=pssr\n", UpscalerKind::Game, UpscalerKind::Fsr3);
	fails(UpscalerKind::Qssr, IP::Because::BadEnd);
	p = V2Build(GetState());
	CHECK(GetState().page == Page::FallbackAsk && p.rows.size() == 2 && p.header.size() == 1 && p.title == "Upscaler: FSR 3.1.6 (Kyty)");
	SetState({});
	IP::ClearFallback("upscaler");
	CHECK(!HasKey("KYTY_UPSCALER"));
	g_run.picks = g_run.on_pssr = false;

	// PS5 Pro chosen in this run beside "Game": Kyty picks at the next start. An older file with both keeps what it meant.
	Write("KYTY_UPSCALER=game\n");
	Start({{"KYTY_UPSCALER", "game"}});
	Open();
	CHECK(!V2Opt(V2ImageNow().plan, RowKey::Source, 1).reason.starts_with("not_with"));
	V2StepImage(RowKey::Source, 1);
	Close();
	CHECK(Has("KYTY_IMAGE_SOURCE=pssr") && !HasKey("KYTY_UPSCALER"));
	Write("KYTY_UPSCALER=game\nKYTY_IMAGE_SOURCE=pssr\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_IMAGE_SOURCE", "pssr"}});
	Open();
	r = Row(RowKey::Source);
	if (!r.greyed) std::fprintf(stderr, "Upscaling mode: %s, %s\n", r.value.c_str(), r.desc.c_str());
	CHECK(r.greyed && r.desc.find("Not with Upscaler: Game. ") != std::string::npos);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_IMAGE_SOURCE=pssr") && Has("KYTY_UPSCALER=game"));
	Open();
	V2StepImage(RowKey::Source, 1); // (away and back: he wants it)
	V2StepImage(RowKey::Source, 1);
	CHECK(!Row(RowKey::Source).greyed);
	Close();
	CHECK(Has("KYTY_IMAGE_SOURCE=pssr") && !HasKey("KYTY_UPSCALER"));
	setenv("KYTY_QSSR", "0", 1);
}

// The page Game: the option that leaves a setting to the game is called "Game" there too, as in the row's value.
static void SettingsOfTheGame() {
	g_run.graphics = {.active = true, .settings = {{.label = "Shadows", .original_known = true, .formatted_staged = "Low", .formatted_effective = "Low", .formatted_original = "High"}}};
	V2Page page;
	V2GameRows(page);
	CHECK(page.rows.at(0).detail == "Game: High \xc2\xb7 now: Low");
	for (const auto& row: page.rows) CHECK((row.label + row.value + row.detail + row.desc).find("game's own") == std::string::npos);
	g_run.graphics = {};
}

// The title's own setting has a size, its fourth tier's, and its PSSR packets another: the overlay, the status line and the line under the rows say the packets'.
static void SizeOfThePackets() {
	const auto image = [] { return V2ImageNow(false); };
	const auto line  = [&] { const auto im = image(); return IP::PictureLine(im.plan_run, im.caps, im.run); };
	Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_IMAGE_SOURCE", "pssr"}});
	g_run.tier = {.status = 1, .ready = true, .tier = 3};
	CHECK(PictureOf(image()).render_h == 1872 && line().starts_with("1872p") && RrStatus(RrViewNow()).ends_with("now 1872p")); // (without the route)
	g_run.on_pssr = true;
	CHECK(PictureOf(image()).render_h == 0 && !PictureOf(image()).up_to && line().starts_with("The game's size") && RrStatus(RrViewNow()).find("now") == std::string::npos);
	g_run.packets = {.lines = 1368};
	CHECK(PictureOf(image()).render_h == 1368 && !PictureOf(image()).up_to && line().starts_with("1368p") && RrStatus(RrViewNow()).ends_with("now 1368p"));
	g_run.packets.goes_below = true;
	CHECK(PictureOf(image()).render_h == 1368 && PictureOf(image()).up_to && line().starts_with("Up to 1368p") && RrStatus(RrViewNow()).ends_with("now up to 1368p"));
	g_run.on_pssr = false, g_run.packets = {}, g_run.tier = {};

	// The overlay has the size of the game's last picture beside the most, where the size changes at all.
	const auto shows = [&](int now, int most, bool up_to) {
		const auto p = PictureOf(image());
		return p.now_h == now && p.render_h == most && p.up_to == up_to;
	};
	g_run.on_pssr = true;
	g_run.packets = {.lines = 1080, .goes_below = true, .now = 864};
	CHECK(shows(864, 1080, true));
	g_run.packets = {.lines = 1080, .now = 1080};
	CHECK(shows(0, 1080, false)); // (it stays)
	g_run.packets.varies = true;
	CHECK(shows(1080, 1080, false)); // (for the moment)
	g_run.bounds = {.status = 1, .ready = true, .min = 20.8, .max = 60};
	CHECK(shows(1080, 1296, true)); // (an engine's limit is known: it may go higher at any time)
	g_run.packets = {.lines = 1296, .goes_below = true, .now = 1296};
	CHECK(shows(1296, 1296, true));
	g_run.packets = {};
	CHECK(shows(0, 0, false)); // (no packets: the picture is made another way, and what of that is not known)
	g_run.on_pssr = false;
	CHECK(shows(0, 1296, true)); // (its own way, which is not read)
	g_run.scene_lines = 900;
	CHECK(shows(900, 1296, true));
	g_run.scene_lines = 1440; // (more than there should be: what is seen counts)
	CHECK(shows(1440, 1440, true));
	g_run.bounds = {}, g_run.scene_lines = 720;
	CHECK(PictureOf(image()).now_h == 0); // (one size, which the line has already)
	g_run.scene_lines = 0;

	// Each mode of the title has a size, written at this start: the line has both, and "now" once, for what runs.
	const auto status = [] { return RrStatus(RrViewNow()); };
	g_run.modes       = {.decided = true, .status = 1, .base_h = 1440, .max_h = 2160, .two_modes = true};
	CHECK(status() == "As on a PS5: 1440p Performance, 4K Cinematic");
	g_run.modes.width = 1280, g_run.modes.height = 720;
	CHECK(status() == "Now 720p Performance, 4K Cinematic");
	g_run.on_pssr = true;
	CHECK(status() == "720p Performance, 4K Cinematic");
	g_run.packets = {.lines = 720};
	CHECK(status() == "720p Performance, 4K Cinematic \xc2\xb7 now 720p");
	g_run.packets = {.lines = 2160}; // (the other mode)
	CHECK(status() == "720p Performance, 4K Cinematic \xc2\xb7 now 2160p");
	g_run.modes.every_mode = true, g_run.packets = {.lines = 720};
	CHECK(status() == "720p in both modes \xc2\xb7 now 720p");
	g_run.modes.two_modes = false, g_run.modes.height = 0, g_run.packets = {.lines = 2160};
	CHECK(status() == "4K, as on a PS5 \xc2\xb7 now 2160p");
	g_run.on_pssr = false, g_run.packets = {}, g_run.modes = {};
}

// ---- HLX DLSS's one-time set-up, asked for from the running game (dlssSetup.h) ----
static constexpr const char* kOffer = "about 5 minutes|about 25 minutes|auto";
static V2Page Asked() { return V2Build(GetState()); }
static bool   Says(const V2Page& p, const std::string& line) { return std::find(p.header.begin(), p.header.end(), line) != p.header.end(); }
static void   OpenMenu() {
	V2MenuOpened();
	Open();
}
static void Circle() { (void)V2Navigate(0, 0, false, true); }
static void Cross() { (void)V2Navigate(0, 0, true, false); }

static void NotSetUp() {
	g_run.no_dlss = true;
	g_run.restart = 75;
	const auto start = [](const char* offer = kOffer) {
		Write("KYTY_UPSCALER=hlx_fsr4\n");
		Start({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_MENU_DLSS_SETUP", offer}, {"KYTY_MENU_HLX_VULKAN", "1"}});
		g_run.restarted = 0;
		OpenMenu();
	};
	// The question, and Later: the choice is for the next start, what runs goes on, and nothing asks again by itself.
	start();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	CHECK(GetState().page == Page::DlssAsk);
	auto p = Asked();
	CHECK(p.title == "Set up HLX DLSS?" && Says(p, "The game restarts. About 5 minutes, once. Needs internet.") && Says(p, "Progress the game has not saved is lost."));
	CHECK(p.prompts.size() == 2 && std::string(p.prompts[0].label) == "Restart and set up" && std::string(p.prompts[1].label) == "Later");
	const std::string tv = "Meanwhile only the TV shows how far it is.";
	CHECK(!Says(p, tv));
	g_run.afar = true;
	CHECK(Says(Asked(), tv));
	g_run.afar = false;
	Circle();
	CHECK(GetState().page == Page::Settings && g_run.settings.upscaler == UpscalerKind::Hlx && StagedNow().Count() == 0 && NextStartChanges() == 1);
	auto r = Row(RowKey::Upscaler);
	CHECK(!r.greyed && r.next && r.value == "HLX DLSS (Model E)" && r.detail == "Set up at the next start" && r.desc.find("Cross: set it up now.") != std::string::npos);
	CloseMenu();
	CHECK(GetState().page == Page::Closed && g_run.restarted == 0);
	CHECK(Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALER_BEFORE=hlx_fsr4") && Has("KYTY_DLSS_SETUP_ASKED=1") && g_message.empty());
	OpenMenu();
	Choose(RowKey::Upscaler, "game");
	CHECK(GetState().page == Page::Settings && StagedNow().up);
	Choose(RowKey::Upscaler, "hlx_dlss_e"); // (a step over it)
	CHECK(GetState().page == Page::Settings);
	Row(RowKey::Upscaler).activate(); // Cross on the row
	CHECK(GetState().page == Page::DlssAsk);
	Cross();
	CHECK(GetState().page == Page::Closed && g_run.restarted == 1 && Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALER_BEFORE=hlx_fsr4") && Has("KYTY_DLSS_SETUP_ASKED=1"));

	// Another choice takes the order back.
	start();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	Circle();
	Choose(RowKey::Upscaler, "fsr3");
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALER=fsr3") && !HasKey("KYTY_DLSS_SETUP_ASKED") && !HasKey("KYTY_UPSCALER_BEFORE"));

	// Other changes for the next start still ask, and say what comes first; so does Restart game. What is staged is not taken along.
	start();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	Circle();
	V2StepImage(RowKey::Source, 1);
	CHECK(V2AskRestart({}) && Says(Asked(), "HLX DLSS is set up first. About 5 minutes, once. Needs internet.") && Says(Asked(), "2 changes take effect when the game restarts."));
	SetState({Page::ConfirmRestart, ConfirmCancel});
	CHECK(Says(Asked(), "HLX DLSS is set up first. About 5 minutes, once. Needs internet."));
	Open();
	Choose(RowKey::FrameGen, "fsr3");
	Row(RowKey::Upscaler).activate();
	CHECK(Says(Asked(), "Changes that are not applied yet are dropped."));
	Cross();
	CHECK(g_run.restarted == 1 && g_run.framegen == FrameGenMode::Off && StagedNow().Count() == 0);

	// PS on the question: Later, and the menu closes.
	start();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	CloseMenu();
	CHECK(GetState().page == Page::Closed && g_run.restarted == 0 && Has("KYTY_DLSS_SETUP_ASKED=1"));

	// Vulkan is chosen too: its time.
	start();
	StepUpscaling(UpItemHlxBackend, 1);
	Circle();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	CHECK(Says(Asked(), "The game restarts. About 25 minutes, once. Needs internet."));

	// Stopped or failed before this start: the one of before runs, HLX DLSS stays chosen for the next one, and the row says why it waits. No dialog sets it back, and
	// leaving the menu asks for no restart. Whatever is saved now, the choice and what runs meanwhile are in the file.
	const auto waits = [](const char* why, const char* code) {
		Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_UPSCALER_BEFORE=fsr3\n");
		const std::string told = std::string("upscaler|HLX DLSS (Model E)|FSR 3.1.6 (Kyty)|") + why + ". Kyty tries again at the next game start|paused|fsr3|" + code;
		Start({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_MENU_DLSS_SETUP", kOffer}, {"KYTY_FALLBACKS", told.c_str()}});
		g_run.restarted = 0;
		OpenMenu();
	};
	for (const auto& [why, code]: {std::pair {"Its set-up was stopped", "set_up_stopped"}, {"Its set-up failed: no connection to a download", "set_up_failed"}}) {
		waits(why, code);
		const auto told = FallbacksNow(); // (no dialog: FallbackNoticeTick)
		CHECK(told.size() == 1 && !IP::FallbackLasting(told[0]) && !IP::PauseIsNews(told[0]));
		r = Row(RowKey::Upscaler);
		CHECK(GetState().page == Page::Settings && NextStartChanges() == 1 && r.value == "HLX DLSS (Model E)" && r.next && !r.greyed); // (what a restart would change)
		CHECK(r.detail == (std::string(why).find("stopped") != std::string::npos ? "Set-up stopped" : "Set-up failed") && r.desc.find(why) != std::string::npos && r.desc.find(why) == r.desc.rfind(why)); // (said once)
		CHECK(r.desc.find("Cross: set it up now.") != std::string::npos && r.desc.find("FSR 3.1.6 (Kyty)") != std::string::npos);
		// (what Kyty says of the one that runs is not the reason)
		IP::ReportFallback("upscaler", {.asked = "FSR 3.1.6 (Kyty)", .runs = IP::RunsAs(UpscalerKind::Game), .why = {IP::Because::NoScene}, .state = IP::FallbackState::Paused});
		CHECK(Row(RowKey::Upscaler).detail == r.detail);
		IP::ClearFallback("upscaler");
		SaveMenuChoice();
		CloseMenu();
		CHECK(GetState().page == Page::Closed && Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALER_BEFORE=fsr3") && !HasKey("KYTY_DLSS_SETUP_ASKED"));
	}
	OpenMenu(); // Cross on the row: at once, whatever became of the last try
	Row(RowKey::Upscaler).activate();
	Cross();
	CHECK(g_run.restarted == 1 && Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALER_BEFORE=fsr3") && Has("KYTY_DLSS_SETUP_ASKED=1"));
	waits("Its set-up was stopped", "set_up_stopped"); // another choice ends it
	Choose(RowKey::Upscaler, "hlx_fsr4");
	Apply();
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_fsr4") && !HasKey("KYTY_UPSCALER_BEFORE") && g_run.settings.upscaler == UpscalerKind::Hlx);
	waits("Its set-up failed: the drive is full", "set_up_failed"); // nor does what is in its way now take it out of the file
	setenv("KYTY_MENU_DLSS_SETUP", "missing:dlss_space", 1);
	SaveMenuChoice();
	CHECK(Row(RowKey::Upscaler).greyed);
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_UPSCALER_BEFORE=fsr3") && g_message.empty());

	// The game cannot restart itself: Later alone.
	start();
	g_run.restart = 0;
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	p = Asked();
	CHECK(p.prompts.size() == 1 && std::string(p.prompts[0].label) == "Later" && Says(p, "Kyty can't restart the game here. It is set up at the next game start. About 5 minutes, once. Needs internet."));
	Cross();
	CHECK(GetState().page == Page::DlssAsk && g_run.restarted == 0);
	Circle();
	CHECK(!Row(RowKey::Upscaler).activate);
	Close();
	CHECK(Has("KYTY_UPSCALER=hlx_dlss_e") && Has("KYTY_DLSS_SETUP_ASKED=1"));
	g_run.restart = 75;

	// No start can build it: grey, with the reason, and no question.
	for (const char* why: {"", "missing:dlss_setup", "missing:dlss_space"}) {
		start(why);
		Choose(RowKey::Upscaler, "hlx_dlss_e");
		CHECK(GetState().page == Page::Settings && Row(RowKey::Upscaler).greyed && Row(RowKey::Upscaler).desc.find(IP::ReasonText(*why != '\0' ? why : "missing:hlx_dlss")) != std::string::npos);
		Close();
		CHECK(!HasKey("KYTY_DLSS_SETUP_ASKED"));
	}
	g_run.no_dlss = false;
	g_run.restart = 0;
}

static void SetUpAlready() {
	g_run.restart = 75;
	const auto start = [](const char* built) {
		Write("KYTY_UPSCALER=hlx_fsr4\n");
		Start({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_MENU_DLSS_SETUP", std::strcmp(built, "built") == 0 ? "" : kOffer}, {"KYTY_MENU_HLX_VULKAN", built}});
		g_run.restarted = 0;
		OpenMenu();
	};
	start("built");
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	CHECK(GetState().page == Page::Settings && StagedNow().up && !Row(RowKey::Upscaler).next && Row(RowKey::Upscaler).detail.empty());
	Apply();
	CHECK(g_run.settings.upscaler == UpscalerKind::HlxDlss);
	// Vulkan, built: the restart question that every such choice has.
	StepUpscaling(UpItemHlxBackend, 1);
	CHECK(GetState().page == Page::Settings && Row(RowKey::HlxBackend).detail.empty());
	CloseMenu();
	CHECK(GetState().page == Page::AskRestart && Asked().header.size() == 2);
	Circle();
	CHECK(Has("KYTY_HLX_BACKEND=vulkan") && !HasKey("KYTY_DLSS_SETUP_ASKED"));
	// Not built: its own question, with its own time.
	start("1");
	StepUpscaling(UpItemHlxBackend, 1);
	CHECK(GetState().page == Page::DlssAsk && Asked().title == "Set up HLX DLSS for Vulkan?" && Says(Asked(), "The game restarts. About 25 minutes, once. Needs internet."));
	Circle();
	CHECK(Row(RowKey::HlxBackend).detail == "Set up at the next start");
	CloseMenu();
	CHECK(GetState().page == Page::Closed && Has("KYTY_HLX_BACKEND=vulkan") && Has("KYTY_DLSS_SETUP_ASKED=1") && Has("KYTY_UPSCALER=hlx_fsr4") && !HasKey("KYTY_UPSCALER_BEFORE"));
	OpenMenu();
	StepUpscaling(UpItemHlxBackend, 1); // (back to D3D12)
	Close();
	CHECK(Has("KYTY_HLX_BACKEND=d3d12") && !HasKey("KYTY_DLSS_SETUP_ASKED"));
	// Its set-up failed before this start: D3D12 runs, Vulkan stays chosen.
	Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_HLX_BACKEND=vulkan\n");
	Start({{"KYTY_UPSCALER", "hlx_dlss_e"}, {"KYTY_HLX_BACKEND", "d3d12"}, {"KYTY_MENU_DLSS_SETUP", kOffer}, {"KYTY_MENU_HLX_VULKAN", "1"},
	       {"KYTY_FALLBACKS", "hlx_backend|Vulkan|D3D12|Its set-up failed: HelixSR stopped with an error. Kyty tries again in a day|paused|d3d12|set_up_failed"}});
	OpenMenu();
	CHECK(NextStartChanges() == 0 && Row(RowKey::HlxBackend).value == "Vulkan" && Row(RowKey::HlxBackend).detail == "Set-up failed");
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_HLX_BACKEND=vulkan") && Has("KYTY_UPSCALER=hlx_dlss_e") && !HasKey("KYTY_UPSCALER_BEFORE"));
	g_run.restart = 0;
}

// What the player sees of it, as BMP files.
static void Pictures(const std::string& folder) {
	ImGui::CreateContext();
	auto& io       = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	for (const char* path: {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf"}) {
		if (std::filesystem::exists(path) && g_menu_font == nullptr) SetGameMenuFont(io.Fonts->AddFontFromFileTTF(path));
	}
	const auto save = [&](const char* name) {
		for (const auto& [w, h]: {std::pair {1920, 1080}, {1280, 800}}) {
			io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
			for (int i = 0; i < 2; i++) { // (a window is there with the second frame)
				ImGui::NewFrame();
				TvOnly::NewFrame();
				DrawGameMenu(vk::Extent2D {static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
				ImGui::Render();
				if (i == 0) MenuPicture textures(1, 1, 0);
			}
			CHECK(MenuPicture(w, h, IM_COL32(70, 96, 120, 255)).Save(folder + "/" + name + "-" + std::to_string(w) + "x" + std::to_string(h) + ".bmp"));
		}
	};
	Write("KYTY_UPSCALER=game\nKYTY_FRAMEGEN=fsr3\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_FRAMEGEN", "fsr3"}});
	VideoOut::AntiLag::Driver::Get().Choose(true);
	OpenMenu();
	save("menu-antilag");
	SetState({});
	V2XefgAsk();
	save("menu-xefg");
	SetState({});
	g_run.no_dlss = true;
	g_run.restart = 75;
	Write("KYTY_UPSCALER=hlx_fsr4\n");
	Start({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_MENU_DLSS_SETUP", kOffer}, {"KYTY_MENU_HLX_VULKAN", "1"}});
	OpenMenu();
	Choose(RowKey::Upscaler, "hlx_dlss_e");
	save("menu-question");
	Circle();
	save("menu-row");
	StepUpscaling(UpItemHlxBackend, 1);
	save("menu-question-vulkan");
	SetState({});
	for (const auto& [name, why]: {std::pair {"menu-row-stopped", "Its set-up was stopped"}, {"menu-row-failed", "Its set-up failed: no connection to a download"}}) {
		Write("KYTY_UPSCALER=hlx_dlss_e\nKYTY_UPSCALER_BEFORE=hlx_fsr4\n");
		const std::string told = std::string("upscaler|HLX DLSS (Model E)|HLX FSR 4.1.2 Lite|") + why + ". Kyty tries again at the next game start|paused|hlx_fsr4|" + (why[11] == 'w' ? "set_up_stopped" : "set_up_failed");
		Start({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_MENU_DLSS_SETUP", kOffer}, {"KYTY_MENU_HLX_VULKAN", "1"}, {"KYTY_FALLBACKS", told.c_str()}});
		OpenMenu();
		save(name);
		SetState({});
	}
	// What does not run as chosen, in play: the rows' words and the page's head.
	Write("KYTY_UPSCALER=hlx_fsr4\nKYTY_FRAMEGEN=fsr3\n");
	Start({{"KYTY_UPSCALER", "hlx_fsr4"}, {"KYTY_FRAMEGEN", "fsr3"}});
	IP::ReportFallback("upscaler", {.asked = IP::UpscalerName(UpscalerKind::Hlx), .runs = IP::RunsAs(UpscalerKind::Game), .why = {IP::Because::NoScene}, .state = IP::FallbackState::Paused});
	IP::ReportFallback("framegen_room", {.asked = IP::FrameGenName(FrameGenMode::Fsr3), .why = {IP::Because::Limit, "30"}, .state = IP::FallbackState::Paused});
	OpenMenu();
	save("menu-paused");
	SetState({});
	IP::ClearFallback("upscaler");
	IP::ClearFallback("framegen_room");
	// The Frame rate cap "Unlocked", with what holds it.
	g_run.no_dlss = false;
	g_run.restart = 0;
	using Is      = VideoOut::Vrr::Unlocked;
	const struct {
		const char* name;
		Is          is;
		uint32_t    vblanks = 60, pictures = 120, screen = 120;
		bool        keeps_speed = false;
	} caps[] = {{"cap-unlocked", Is::Acts},
	            {"cap-unlocked-keeps-speed", Is::Acts, 60, 120, 120, true},
	            {"cap-unlocked-60hz-screen", Is::Screen, 60, 60, 60},
	            {"cap-unlocked-decky-60", Is::OutputRate},
	            {"cap-unlocked-limit-60", Is::FrameLimit, 60, 60},
	            {"cap-unlocked-limit-40", Is::FrameLimit, 60, 40},
	            {"cap-unlocked-second-picture", Is::FlipGroup},
	            {"cap-unlocked-framegen", Is::FrameGeneration},
	            {"cap-unlocked-own-120", Is::OwnHighRate, 120}};
	for (const auto& c: caps) {
		Write("KYTY_FLIP_RATE=unlocked\n");
		Start({{"KYTY_FRAMEGEN", c.is == Is::FrameGeneration ? "fsr3" : "off"}});
		g_run.flip        = IP::kCapUnlocked;
		g_run.unlocked    = c.is;
		g_run.vblanks     = c.vblanks;
		g_run.pictures    = c.pictures;
		g_run.screen      = c.screen;
		g_run.keeps_speed = c.keeps_speed;
		MenuState at {Page::Settings};
		const auto rows = V2Build(at).rows;
		at.selected     = static_cast<int>(std::find_if(rows.begin(), rows.end(), [](const V2Row& r) { return r.label == IP::RowLabel(RowKey::FpsCap); }) - rows.begin());
		SetState(at);
		save(c.name);
		SetState({});
	}
}

// The Tone curve row: it acts at once, its line is written once the player changed it, and a saved choice outlives a start without HDR, where it is greyed.
static void ToneCurveOfTheMenu() {
	const auto curve = [] { return g_run.tone_curve; };
	const auto saved = [](const std::function<void()>& change) {
		Open();
		change();
		SaveMenuChoice();
		Close();
	};
	using Picture::Control::ToneCurve;
	Write("KYTY_TONE_CURVE=vanilla_plus\n"); // (a title without the table: the line stays as it is, and there is no row)
	Start({});
	saved([] { CHECK(!V2ImageNow().plan.Row(RowKey::ToneCurve).visible); });
	CHECK(Has("KYTY_TONE_CURVE=vanilla_plus"));

	g_run.tone_table = g_run.hdr = true;
	Write("");
	Start({});
	saved([] { CHECK(Row(RowKey::ToneCurve).value == "Game" && !Row(RowKey::ToneCurve).next); });
	CHECK(!HasKey("KYTY_TONE_CURVE"));
	saved([] { V2StepImage(RowKey::ToneCurve, 1); });
	CHECK(curve() == ToneCurve::VanillaPlus && Has("KYTY_TONE_CURVE=vanilla_plus"));
	saved([] { Row(RowKey::ToneCurve).reset(); });
	CHECK(curve() == ToneCurve::Game && Has("KYTY_TONE_CURVE=game"));

	g_run.hdr = false;
	Write("KYTY_TONE_CURVE=vanilla_plus\n");
	Start({});
	g_run.tone_curve = ToneCurve::VanillaPlus;
	saved([] { CHECK(Row(RowKey::ToneCurve).value == "Vanilla+" && Row(RowKey::ToneCurve).greyed && Row(RowKey::ToneCurve).desc.find("Needs HDR") != std::string::npos); });
	CHECK(Has("KYTY_TONE_CURVE=vanilla_plus"));
	g_run.tone_table = false, g_run.tone_curve = ToneCurve::Game;
}

// The Frame rate cap of a title that has neither a profile nor a PSSR route (I136): its line is written once the player changed the row, and before that the file
// stays as it is, whatever rate runs (a title default, or an env file that is pinned over the line).
static void CapWithoutAnUpscaler() {
	g_run.profile = false;
	CHECK(!NativeUpscaler::TitleSupported() && Loader::PssrUnlock::Find(IP::Catalog::CanonicalTitle(g_run.title.c_str()), g_run.version.c_str()) == nullptr);
	const auto saved = [] {
		Open();
		SaveMenuChoice();
		Close();
	};
	Start({});
	g_run.flip = 1;
	Write("KYTY_SHARPEN=3\n");
	saved();
	CHECK(!HasKey("KYTY_FLIP_RATE"));
	Write("KYTY_FLIP_RATE=2\nKYTY_AUDIO_X=1\n");
	saved();
	CHECK(Has("KYTY_FLIP_RATE=2") && Has("KYTY_AUDIO_X=1"));
	const auto lines = [] {
		const std::string text = "\n" + ReadFile();
		int               n    = 0;
		for (size_t at = 0; (at = text.find("\nKYTY_FLIP_RATE=", at)) != std::string::npos; at++) n++;
		return n;
	};
	Open();
	V2StepImage(RowKey::FpsCap, 1);
	SaveMenuChoice();
	Close();
	CHECK(g_run.flip == 2 && Has("KYTY_FLIP_RATE=2") && lines() == 1);
	Open();
	V2StepImage(RowKey::FpsCap, 1); // the game's own
	SaveMenuChoice();
	Close();
	CHECK(g_run.flip == -1 && Has("KYTY_FLIP_RATE=title") && lines() == 1);
	Open();
	V2StepImage(RowKey::FpsCap, 1);
	SaveMenuChoice();
	Close();
	CHECK(g_run.flip == 0 && Has("KYTY_FLIP_RATE=0") && Has("KYTY_AUDIO_X=1") && lines() == 1);
	// A file without the line gets one; and the row's own way back.
	Write("");
	Open();
	V2StepImage(RowKey::FpsCap, 1);
	SaveMenuChoice();
	Close();
	CHECK(g_run.flip == 1 && Has("KYTY_FLIP_RATE=1"));
	Open();
	Row(RowKey::FpsCap).reset();
	Close();
	CHECK(g_run.flip == -1 && Has("KYTY_FLIP_RATE=title") && !HasKey("KYTY_UPSCALER") && !HasKey("KYTY_FRAMEGEN"));
}

// Unlocked chosen in play, saved, and there again at the next start; one that is kept from another screen stays in the file, with the reason.
static void UnlockedInTheMenu() {
	using Is = VideoOut::Vrr::Unlocked;
	Write("KYTY_UPSCALER=game\n");
	Start({{"KYTY_UPSCALER", "game"}});
	g_run.flip     = -1;
	g_run.unlocked = Is::Acts;
	g_run.pictures = g_run.screen = 120;
	Open();
	V2StepImage(RowKey::FpsCap, 1);
	CHECK(g_run.flip == IP::kCapUnlocked);
	const V2Row acts = Row(RowKey::FpsCap);
	CHECK(acts.value == "Unlocked" && !acts.greyed && acts.desc == "Up to 120 fps. Some games stay at 60, some run too fast.");
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FLIP_RATE=unlocked"));
	// What holds it now stands in place of its text; nothing is greyed that a change of the player's frees.
	g_run.unlocked    = Is::FrameLimit;
	g_run.pictures    = 60;
	g_run.keeps_speed = true;
	Open();
	const V2Row held = Row(RowKey::FpsCap);
	CHECK(held.value == "Unlocked (now 60 fps)" && !held.greyed && held.desc == "60 fps with a frame limit.");
	g_run.keeps_speed = false;
	g_run.unlocked    = Is::OwnHighRate;
	g_run.vblanks = g_run.pictures = 120;
	CHECK(Row(RowKey::FpsCap).value == "120 fps" && !Row(RowKey::FpsCap).greyed && Row(RowKey::FpsCap).desc.find("Up to 120") == std::string::npos);
	g_run.vblanks = g_run.pictures = g_run.screen = 60;
	g_run.unlocked = Is::Screen;
	Close();
	Write("KYTY_UPSCALER=game\nKYTY_FLIP_RATE=unlocked\n");
	Start({{"KYTY_UPSCALER", "game"}});
	g_run.flip = IP::kCapUnlocked;
	Open();
	const V2Row kept = Row(RowKey::FpsCap);
	CHECK(kept.value == "Unlocked (now 60 fps)" && kept.greyed && kept.desc == "Needs a 120 Hz screen.");
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FLIP_RATE=unlocked") && g_message.empty());
	Open();
	V2StepImage(RowKey::FpsCap, 1);
	CHECK(g_run.flip == 0);
	V2StepImage(RowKey::FpsCap, -1); // (not offered here)
	CHECK(g_run.flip == -1);
	V2StepImage(RowKey::FpsCap, 1);
	SaveMenuChoice();
	Close();
	CHECK(Has("KYTY_FLIP_RATE=0"));
	g_run.flip = -1;
}
static void XefgFromTheMenu(const std::filesystem::path& root) {
	const auto data = root / "xefg-data", folder = data / "KytyPS5-Native" / "xefg";
	setenv("XDG_DATA_HOME", data.c_str(), 1);
	g_run.xefg_loads  = true;
	g_run.xefg_folder = folder.string();
	const int  xefg = IP::OptionIndex(RowKey::FrameGen, "xefg");
	const auto row  = [] { return Row(RowKey::FrameGen); };
	Write("KYTY_UPSCALER=game\nKYTY_FRAMEGEN=lsfg\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_FRAMEGEN", "lsfg"}});
	g_run.framegen = static_cast<Picture::Control::FrameGenMode>(xefg - 1);
	Open();
	row().step(1);
	CHECK(GetState().page == Page::XefgAsk && g_run.xefg_started == 0);
	const V2Page ask = V2Build(GetState());
	CHECK(ask.title == "Download Intel XeFG?" && ask.prompts.size() == 2);
	ask.on_accept();
	CHECK(g_run.xefg_started == 1 && GetState().page == Page::Settings);
	CHECK(row().value == "Downloading 25 %" && row().detail == "libxess_fg.dll" && !row().step);
	row().activate();
	CHECK(StagedNow().Count() == 0);
	g_after_xefg = true;
	MakoModel::Start(MakoModel::What::Xefg);
	CHECK(StagedNow().Count() == 0);
	std::filesystem::create_directories(folder);
	for (const char* name: {"libxess_fg.dll", "xefg-vulkan.bin"}) std::ofstream(folder / name) << "x";
	g_run.xefg = {.job = MakoModel::Job::Done, .text = "Intel XeFG downloaded", .here = true};
	(void)row();
	CHECK(StagedNow().fg && StagedNow().framegen == Picture::Control::FrameGenMode::Xefg);
	CHECK(row().value == IP::OptionLabel(RowKey::FrameGen, xefg) && !row().greyed);
	Close();
	std::filesystem::remove_all(folder);
	g_run.xefg = {};
	Write("KYTY_UPSCALER=game\nKYTY_FRAMEGEN=xefg\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_FRAMEGEN", "xefg"}});
	Open();
	CHECK(row().greyed && row().activate);
	row().activate();
	CHECK(GetState().page == Page::XefgAsk);
	V2Build(GetState()).on_accept();
	std::filesystem::create_directories(folder);
	for (const char* name: {"libxess_fg.dll", "xefg-vulkan.bin"}) std::ofstream(folder / name) << "x";
	g_run.xefg = {.job = MakoModel::Job::Done, .text = "Intel XeFG downloaded", .here = true};
	(void)row();
	CHECK(StagedNow().fg && StagedNow().framegen == Picture::Control::FrameGenMode::Xefg);
	Apply();
	CHECK(g_run.framegen == Picture::Control::FrameGenMode::Xefg);
	Close();
	CHECK(Has("KYTY_FRAMEGEN=xefg"));
	unsetenv("XDG_DATA_HOME");
	g_run.xefg       = {};
	g_run.xefg_loads = false;
}
static V2Row AntiLagRow() {
	V2Page p;
	V2GraphicsRows(p, {Page::Settings});
	const auto it = std::find_if(p.rows.begin(), p.rows.end(), [](const V2Row& r) { return r.label == "Anti-Lag"; });
	CHECK(it != p.rows.end() && it != p.rows.begin() && std::prev(it)->label == IP::RowLabel(RowKey::FrameGen));
	return *it;
}

static void AntiLagSwitch() {
	Write("KYTY_UPSCALER=game\nKYTY_FRAMEGEN=fsr3\n");
	Start({{"KYTY_UPSCALER", "game"}, {"KYTY_FRAMEGEN", "fsr3"}});
	Open();
	CHECK(AntiLagRow().value == "Off" && AntiLagRow().can_right && !AntiLagRow().can_left);
	Close();
	CHECK(!HasKey("KYTY_ANTILAG"));
	Open();
	AntiLagRow().step(1);
	CHECK(AntiLagRow().value == "On" && VideoOut::AntiLag::On());
	Close();
	CHECK(Has("KYTY_ANTILAG=1") && Has("KYTY_FRAMEGEN=fsr3") && VideoOut::AntiLag::SavedChoice() == 1);
	Open();
	AntiLagRow().step(-1);
	CHECK(AntiLagRow().value == "Off" && !VideoOut::AntiLag::On());
	Close();
	CHECK(Has("KYTY_ANTILAG=0") && !Has("KYTY_ANTILAG=1") && VideoOut::AntiLag::SavedChoice() == 0);
}
} // namespace Libs::Graphics

// (one title a process: RunningTitle keeps the first)
int main(int argc, char** argv) {
	Config::Initialize();
	const auto root = std::filesystem::temp_directory_path() / ("kyty-menuchoices-" + std::to_string(::getpid()));
	std::filesystem::create_directories(root / "menu");
	const bool pictures = argc > 2 && std::strcmp(argv[1], "pictures") == 0; // menu_choices_tests pictures <folder>
	const bool other    = argc > 1 && !pictures;
	const bool plain    = other && std::string_view(argv[1]) == "without-an-upscaler";
	if (other) g_run.title = "PPSA07631", g_run.version = "01.005.002";
	if (plain) g_run.title = "PPSA99999", g_run.version = "01.000.000";
	g_file = root / "menu" / g_run.title;
	setenv("KYTY_MENU_SETTINGS", g_file.c_str(), 1);
	setenv("KYTY_TITLE_PROFILES_DIR", KYTY_TITLE_PROFILES, 1);
	setenv("KYTY_QSSR", "0", 1); // (whatever it is without a word; KytysPick turns it on)
	unsetenv("KYTY_OVERLAY_NEW"); // the new overlay is the one that comes without a word
	if (pictures) {
		Libs::Graphics::Pictures(argv[2]);
	} else if (plain) {
		Libs::Graphics::CapWithoutAnUpscaler();
	} else if (other) {
		Libs::Graphics::WithoutAProfile();
	} else {
		Libs::Graphics::AnotherUpscalerAndBack();
		Libs::Graphics::NameOfTheGamesOwn();
		Libs::Graphics::OverlayForEveryGame();
		Libs::Graphics::NoLineStaysNone();
		Libs::Graphics::WhatCannotBeUsed();
		Libs::Graphics::ImageSource();
		Libs::Graphics::SettingsOfTheGame();
		Libs::Graphics::SizeOfThePackets();
		Libs::Graphics::MakoProgram();
		Libs::Graphics::SavedPercentage();
		Libs::Graphics::SizeOfTheEngine();
		Libs::Graphics::OneLineAKey();
		Libs::Graphics::ToneCurveOfTheMenu();
		Libs::Graphics::WhatStopped();
		Libs::Graphics::WhatPauses();
		Libs::Graphics::KytysPick();
		Libs::Graphics::SwitchedOff();
		Libs::Graphics::Again();
		Libs::Graphics::NotSetUp();
		Libs::Graphics::SetUpAlready();
		for (const char* which: {"without-a-profile", "without-an-upscaler"}) {
			const int without = std::system(("exec '" + std::filesystem::read_symlink("/proc/self/exe").string() + "' " + which).c_str());
			CHECK(without == 0);
		}
		Libs::Graphics::UnlockedInTheMenu();
		Libs::Graphics::AntiLagSwitch();
		Libs::Graphics::XefgFromTheMenu(root);
	}
	std::filesystem::remove_all(root);
	std::puts("menu choices tests passed");
	std::fflush(stdout);
	_exit(0);
}
