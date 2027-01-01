// One game's run (src/graphics/picture/run/) with threads: what happens when the menu, the automatic start, the game and the frame worker want something at
// the same time. The run is the real one, made for each test over an emulator of the test's own (run/emulator.h); there is no GPU, no game and no helper
// program; the upscaler that starts is a made-up server (fakeBoard.h). What the run does for a frame, word for word, is in picture_golden_tests.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "fakeBoard.h"
#include "graphics/guest_gpu/pssr.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/stagedRows.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/generators.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/framegen/unusableFrames.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/ledger/missingGuides.h"
#include "graphics/picture/memory/pressure.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/dump.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/gameRun.h"
#include "graphics/picture/run/written.h"
#include "graphics/picture/run/menuRoom.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/inFrame.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/upscalers.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"
#include "picture/fakeShaders.h"
#include "picture/meanwhile.h"

using namespace Picture;
using Control::FrameGenMode;
using Control::FrameGenName;
using Control::UpscalerKind;
using Titles::Preset;

namespace {
constexpr Memory::SystemMemory kPlenty {6000, 500, 0.0, 5000, 14000, 30000}, kNone {100, 0, 0.0, 5000, 14000, 30000};
Memory::SystemMemory  g_memory = kPlenty;
std::function<void()> g_meanwhile; // once, as an upscaler's library is next looked for (kFull), or the sharpness is passed on: before and after a change is stored
std::mutex            g_memory_mutex; // for both
std::atomic<long>     g_own_takes {0}; // MiB, of the game's own upscaler, while its memory is there
std::atomic<bool>     g_own_there {true};
std::atomic<int>      g_sharpen {-1};
std::atomic<bool>     g_filter_sharpens {false}; // the filter after the picture, and not the upscaler
std::atomic<uint32_t> g_round {8};    // of the title's jitters, whose own has 8 frames
std::atomic<bool>     g_spread {false}; // and whether they come in Kyty's order
std::atomic<int>      g_rounds {0};   // how often the run has changed it
std::atomic<int>      g_by_kyty {-1}; // who makes the picture, as the run has told the loader; -1: not yet
std::atomic<const char*> g_title {"PPSA38500"};
std::atomic<bool>     g_pssr {false}; // the loader has opened the game's PSSR
std::atomic<bool>     g_older {false}; // it is the older library's, with the camera's jitter in its motion
constexpr Libs::Graphics::Pssr::PacketForm kOlderForm {.source = Libs::Graphics::Pssr::Source::PsmlLegacy, .jitter_in_motion = true};
std::atomic<bool>     g_exposed {false}; // and the game takes its output for exposed
std::atomic<Size>     g_live_size {Size {}}; // what the loader sets the render size to in play
std::atomic<Size>     g_largest {Size {}}; // where the game moves its render size by itself on that way: the largest it goes to now
std::atomic<bool>     g_in_headset {false}; // the game shows its picture in a VR headset, for which it makes no PSSR
std::atomic<bool>     g_held {false}; // Kyty's menu has paused the game
std::atomic<double>   g_refused_seconds {0}; // since when Kyty's PSSR library has refused the game something; 0: it has not
std::atomic<Upscale::InFrame*> g_in_frame {nullptr}; // for the next run: the upscaler that works in the game's frame
std::atomic<Run::GameRun*> g_shares {nullptr}; // what the frame generation of this one holds is missing in the system
thread_local int      t_looks = 0;    // how often this thread has read what memory there is
std::atomic<int>      g_looks {0};    // how often anybody has read what memory there is
} // namespace

namespace {
void InTheMiddle() {
	std::function<void()> meanwhile;
	{
		std::lock_guard lock(g_memory_mutex);
		meanwhile = std::exchange(g_meanwhile, nullptr);
	}
	if (meanwhile) meanwhile();
}
constexpr const char* kFullHome = "/kyty-run-tests-home"; // a folder of the helper's with every library in it
} // namespace

extern "C" int access(const char* path, int how) noexcept {
	static const auto real = reinterpret_cast<int (*)(const char*, int)>(dlsym(RTLD_NEXT, "access"));
	if (!std::string_view(path).starts_with(kFullHome)) return real(path, how);
	InTheMiddle();
	return 0;
}

// ---- What a run is linked with and this test plays ----
namespace Picture::Memory {
SystemMemory ReadSystemMemory(bool) {
	SystemMemory now;
	t_looks++, g_looks++;
	{
		std::lock_guard lock(g_memory_mutex);
		now = g_memory;
	}
	const long held = FakeBoard::g_server.holds, swapped = held != 0 ? FakeBoard::g_server.swapped.load() : 0;
	now.available -= held - swapped + (g_own_there ? g_own_takes.load() : 0);
	if (const auto* run = g_shares.load()) now.available -= run->guides.Stage().HeldMiB();
	now.swap_free -= swapped;
	return now;
}
long AvailableMiB() { return ReadSystemMemory(false).available; }
} // namespace Picture::Memory
namespace {
using Env = std::vector<std::pair<const char*, std::string>>;

std::optional<Run::Emulator::ModeSizes> g_mode_sizes {std::in_place}; // what the loader wrote; none: it has not got there yet

constexpr Run::Emulator kEmulator {
    .title_id            = [] { return std::string(g_title); },
    .pro_mode            = [] { return false; },
    .mode_sizes          = [](bool, bool) { return g_mode_sizes; },
    .live_render_size    = [] { return g_live_size.load(); },
    .pssr_open           = [] { return g_pssr.load(); },
    .pssr_session        = [] { return Adapters::Pssr::BaseSession {.on = g_pssr.load(), .own_render_size = g_largest.load() != Size {}, .output = {3840, 2160}, .form = g_older ? kOlderForm : Libs::Graphics::Pssr::PacketForm {.output_exposed = g_exposed.load()}}; },
    .pssr_largest_render = [] { return g_largest.load(); },
    .pssr_undecided      = [] { return false; },
    .pssr_not_in_headset = [] { return g_in_headset.load(); },
    .pssr_refused        = [] { return g_refused_seconds.load() > 0 ? Run::Emulator::PssrRefusal {"its pictures do not fit", g_refused_seconds} : Run::Emulator::PssrRefusal {}; },
    .want_upsampling     = [](bool) {},
    .writes_own_target   = [] { return false; },
    .own_jitter_round    = [] { return 8u; },
    .set_jitter_round    = [](Picture::Facts::JitterSteps steps, const std::string&) { g_round = steps.frames, g_spread = steps.spread, g_rounds++; },
    .picture_by_kyty     = [](bool on) { g_by_kyty = on ? 1 : 0; },
    .holds_game          = [] { return g_held.load(); },
    .sharpen_step        = [] { return g_sharpen.load(); },
    .set_sharpen_step    = [](int step, bool upscaler) { g_sharpen = step, g_filter_sharpens = !upscaler, InTheMiddle(); },
    .mako_variant        = [] { return 0u; },
    .helix_size          = [] { return 0u; },
    .hud_moves           = [] { return Picture::FrameGen::Hud::Wish::Off; },
    .wake_held           = [] {},
    .graphics_waits_for  = [](int) { return false; },
    .lend                = {.give = [](uint64_t, uint64_t) { g_own_there = false; return uint64_t {224} << 20u; }, // (14 of its blocks: PPSA26344's 253 MiB)
                            .take = [](uint64_t, uint64_t) { g_own_there = true; return Memory::LentMemory::Ops::Taken {1, true}; }},
    .qssr                = [](std::string) { return g_in_frame.load(); },
    .call_began          = [](uint64_t) {},
    .output_written      = [](const uint32_t (&)[8]) {},
    .picture_made        = [](const Adapters::CapturedFrame&) {},
    .guides_missing      = [](bool) { return NoGuides::None; },
    .stamps              = [] { return false; },
    .stamp_with          = [](const Gpu::ControlPage*) {},
};

void MemoryIs(const Memory::SystemMemory& now) {
	std::lock_guard lock(g_memory_mutex);
	g_memory = now;
}

// A title that renders at 1440 lines from its start on, with a TAA and a last pass that its profile knows. Never freed, as the one of the emulator.
Run::GameRun& NewRun(const Env& more, const char* title = "PPSA38500", bool loads = true) { // `loads`: its settings
	g_title = title;
	static std::vector<std::string> set;
	for (const auto& name: set) unsetenv(name.c_str());
	set.clear();
	const std::string profiles = KYTY_TITLE_PROFILES;
	Env env = {{"KYTY_QSSR", "0"}, // (whatever it is without a word: what Kyty picks is for the cases that ask for it)
	           {"KYTY_UPSCALER_PROFILE", profiles + "/PPSA38500-01.002.001-4a8b2d1dc72d.json"},
	           {"KYTY_RENDER_PRESET_PATCH", profiles + "/PPSA38500-01.002.001-render-quality.json"},
	           {"KYTY_UPSCALE_PRESET", "quality"},
	           {"KYTY_UPSCALER_RUNTIME_RESULTS", ""}};
	env.insert(env.end(), more.begin(), more.end());
	for (const auto& [name, value]: env) setenv(name, value.c_str(), 1), set.emplace_back(name);
	PictureTests::FakeKfd::Install(FakeBoard::kDrm);
	FakeBoard::g_server.there = FakeBoard::g_server.late = FakeBoard::g_server.dies = false;
	FakeBoard::g_server.takes = FakeBoard::g_server.swapped = 0;
	g_own_takes = 0;
	g_own_there = true;
	g_shares    = nullptr;
	Control::ClearFallback("upscaler");
	g_sharpen = -1;
	g_round   = 8;
	g_spread  = false;
	g_rounds  = 0;
	g_by_kyty = -1;
	MemoryIs(kPlenty);
	static auto& runs = *new std::vector<Run::GameRun*>; // (held, so that a leak checker finds nothing lost)
	auto&        run  = *runs.emplace_back(new Run::GameRun(kEmulator));
	run.title.ReadFiles();
	run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready});
	if (loads) run.choices.Load();
	return run;
}
// In the middle of the next change: `f` on a thread of its own. The change goes on when that has ended, or after a while: when it waits for the change.
std::thread g_other;
void        Meanwhile(std::function<void()> f) {
    std::lock_guard lock(g_memory_mutex);
    g_meanwhile = [f = std::move(f)] {
        static std::atomic<bool> done;
        done    = false;
        g_other = std::thread([f] { f(), done = true; });
        for (int i = 0; i < 50 && !done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
}
void Joined() {
	CHECK(g_other.joinable()); // the change was in its middle once
	g_other.join();
}
} // namespace

const Env kFull = {{"KYTY_HLX_HOME", kFullHome}};
// The player chooses another upscaler; the translator sees at that moment that the game renders at another size, and follows it.
PICTURE_TEST(RunKeepsTheGamesSize) {
	auto& run = NewRun(kFull);
	CHECK(run.choices.Now().preset == Preset::Quality && Titles::LevelSize(run.choices.Now().level).h == 1440);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::HlxFull});
	Joined();
	const auto now = run.choices.Now();
	CHECK(now.upscaler == UpscalerKind::HlxFull);
	CHECK(Titles::LevelSize(now.level).h == 1080 && now.preset == Preset::Performance);
}

// The game goes to another size after the player has looked at the menu, and before his choice of an upscaler gets there: he has not asked for the old one.
PICTURE_TEST(RunAnOldSizeIsNotAsked) {
	auto& run = NewRun({});
	run.choices.RenderAt(Titles::LevelOfSize({1920, 1080}));
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	const auto now = run.choices.Now();
	CHECK(now.upscaler == UpscalerKind::Fsr3 && Titles::LevelSize(now.level).h == 1080 && now.preset == Preset::Performance);
}
// He asks for the size that is in use, and at that moment the game goes to another: he gets the one he has asked for.
PICTURE_TEST(RunTakesTheSizeThatIsThere) {
	auto& run = NewRun(kFull);
	CHECK(run.choices.Now().preset == Preset::Quality);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::HlxFull, .render = {{.preset = Preset::Quality, .level = run.choices.LevelOf(Preset::Quality)}}});
	Joined();
	CHECK(run.choices.Now().preset == Preset::Quality && Titles::LevelSize(run.choices.Now().level).h == 1440);
}

// The player asks for a size, which goes before the one that the game was seen at.
PICTURE_TEST(RunTakesThePlayersSize) {
	auto& run = NewRun(kFull);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::HlxFull, .render = {{.preset = Preset::UltraQuality, .level = run.choices.LevelOf(Preset::UltraQuality)}}});
	Joined();
	CHECK(run.choices.Now().preset == Preset::UltraQuality && Titles::LevelSize(run.choices.Now().level).h > 1440);
}

// The Render resolution row fixes a size, then gives it back: the game, whose table of sizes the profile maps, chooses it again.
PICTURE_TEST(RunGivesTheSizeBack) {
	using Kind = RenderResolution::Kind;
	auto& run  = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA26344-02.002.000-0c5377bb5fa7.json"},
	                     {"KYTY_RENDER_PRESET_PATCH", ""},
	                     {"KYTY_UPSCALE_PRESET", ""}});
	run.title.RunsCode(Run::Title::Code::Profiled); // (its FSR 3 has run)
	run.changes.SetRenderSize({Kind::Fixed, 1440}, true);
	CHECK(Titles::LevelSize(run.choices.Now().level).h == 1440 && run.choices.Now().preset == Preset::Quality);
	run.changes.SetRenderSize({Kind::Default, 0}, true);
	CHECK(run.choices.Now().level == Titles::kNoLevel && run.choices.Now().preset == Preset::Dynamic);
}

// The automatic start is under way when the player chooses: his choice stands, whoever comes first.
PICTURE_TEST(RunPlayerBeforeTheAutomaticStart) {
	const Env automatic = {{"KYTY_UPSCALER", "auto"}, {"KYTY_UPSCALER_AUTO", "fsr3"}, {"KYTY_FRAMEGEN", "fsr3"}};
	auto&     run       = NewRun(automatic);
	Meanwhile([&] {
		run.changes.Apply({.upscaler = UpscalerKind::Hlx});
		run.changes.SetFrameGen(FrameGenMode::Off);
	});
	run.changes.InputProven();
	Joined();
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx);
	CHECK(run.choices.Now().framegen == FrameGenMode::Off);

	auto& before = NewRun(automatic);
	before.changes.Apply({.upscaler = UpscalerKind::Game}); // (the game's own is a choice too)
	before.changes.SetFrameGen(FrameGenMode::Off);
	before.changes.InputProven();
	CHECK(before.choices.Now().upscaler == UpscalerKind::Game && before.choices.Now().framegen == FrameGenMode::Off);

	auto& alone = NewRun(automatic);
	alone.changes.InputProven();
	CHECK(alone.choices.Now().upscaler == UpscalerKind::Fsr3 && alone.choices.Now().framegen == FrameGenMode::Fsr3);
}

// A title with its own FSR 3 loads the settings at that FSR 3's first job. The player who turns frame generation off in the menus before is not overruled then, by
// the start or by the automatic one, not even when the choice comes as they are loaded.
PICTURE_TEST(RunPlayerBeforeTheSettings) {
	const auto own_fsr3 = [](const char* framegen, const char* upscaler) {
		return Env {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA26344-02.002.000-0c5377bb5fa7.json"}, {"KYTY_FRAMEGEN", framegen}, {"KYTY_UPSCALER", upscaler}};
	};
	for (const char* framegen: {"fsr3", "auto"}) {
		for (const char* upscaler: {"fsr3", "auto"}) {
			auto& run = NewRun(own_fsr3(framegen, upscaler), "PPSA26344", false);
			run.changes.SetFrameGen(FrameGenMode::Off);
			run.title.RunsCode(Run::Title::Code::Profiled);
			run.choices.Load();
			run.changes.InputProven();
			CHECK(run.choices.Now().framegen == FrameGenMode::Off);
		}
	}
	for (int i = 0; i < 40; i++) {
		auto&       run = NewRun(own_fsr3("fsr3", "game"), "PPSA26344", false);
		std::thread menu([&] { run.changes.SetFrameGen(FrameGenMode::Off); });
		run.title.RunsCode(Run::Title::Code::Profiled);
		run.choices.Load();
		menu.join();
		CHECK(run.choices.Now().framegen == FrameGenMode::Off);
	}
}

// HLX FSR 4 Full is not among the upscaler files, and HLX DLSS is not built yet: the one cannot be chosen, and Lite stands in for it at the start; the other
// can, for it comes at the next start of the game.
PICTURE_TEST(RunWithoutTheLibraries) {
	auto& run = NewRun({{"KYTY_HLX_HOME", "/nonexistent"}, {"KYTY_HLX_PROTON", "/nonexistent"}, {"KYTY_UPSCALER", "hlx_fsr4_full"}});
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx && run.choices.StoodInFor() == UpscalerKind::HlxFull);
	const auto asked = [](Run::GameRun& r) { // in the menu's row, as the player reads it: what he asked for, not what stands in
		std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (a tick does something every half second)
		r.notices.Tick();
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler") return f.asked;
		}
		return std::string();
	};
	CHECK(asked(run) == Control::UpscalerName(UpscalerKind::HlxFull));
	for (int u = 0; u < static_cast<int>(UpscalerKind::Count); u++) {
		const auto kind = static_cast<UpscalerKind>(u);
		CHECK(run.changes.Available(kind) == (Upscale::Of(kind).comes != Upscale::Library::InSomeReleases));
	}
	CHECK(!run.changes.Available(UpscalerKind::HlxFull) && run.changes.Available(UpscalerKind::HlxDlss));
	run.changes.Apply({.upscaler = UpscalerKind::HlxFull});
	CHECK(run.changes.Refused() && run.changes.Refused()->why.code == Control::Because::NotInFiles);
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx && run.choices.StoodInFor() == UpscalerKind::HlxFull);
	run.changes.Apply({.upscaler = UpscalerKind::HlxDlss});
	CHECK(!run.changes.Refused() && run.choices.Now().upscaler == UpscalerKind::HlxDlss && run.choices.StoodInFor() == UpscalerKind::Game);
	CHECK(asked(run) == Control::UpscalerName(UpscalerKind::HlxDlss));

	auto& there = NewRun({{"KYTY_UPSCALER", "hlx_dlss_e"}}); // (it is started all the same: what is missing is told when the start fails)
	CHECK(there.choices.Now().upscaler == UpscalerKind::HlxDlss && there.choices.StoodInFor() == UpscalerKind::Game);
}

// A title whose profile takes only the dynamic cadence: the player reads which mode he asked for and which one runs, at the start and at a change.
PICTURE_TEST(RunTellsTheCadenceOfTheTitle) {
	const std::string shipped = std::string(KYTY_TITLE_PROFILES) + "/PPSA38500-01.002.001-4a8b2d1dc72d.json";
	std::ifstream     in(shipped);
	auto              profile = nlohmann::json::parse(in);
	profile["runtime"]["taa"]["framegen_cadence"] = "dynamic_only";
	const auto file = std::filesystem::temp_directory_path() / ("kyty-run-tests-" + std::to_string(getpid()) + ".json");
	std::ofstream(file) << profile;

	auto&      run  = NewRun({{"KYTY_UPSCALER_PROFILE", file.string()}, {"KYTY_FRAMEGEN", "fsr3"}});
	const auto told = [] {
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "framegen_cadence") return f.asked + " > " + f.running;
		}
		return std::string();
	};
	const std::string both = std::string(FrameGenName(FrameGenMode::Fsr3)) + " > " + FrameGenName(FrameGenMode::Fsr3Dynamic);
	CHECK(run.title.Profile().framegen.dynamic_only && run.choices.Now().framegen == FrameGenMode::Fsr3Dynamic && told() == both);
	run.changes.SetFrameGen(FrameGenMode::Off);
	CHECK(told().empty());
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	CHECK(run.choices.Now().framegen == FrameGenMode::Fsr3Dynamic && told() == both);
	run.changes.SetFrameGen(FrameGenMode::Off);
	std::filesystem::remove(file);
}

// HLX DLSS is not built on this PC yet: the player reads that, before any packet was tried.
PICTURE_TEST(RunTellsWhatIsNotBuiltYet) {
	const auto told = [](const char* upscaler) {
		auto& run = NewRun({{"KYTY_NATIVE_PSSR", "hlx-hdr"}, {"KYTY_HLX_HOME", "/nonexistent"}, {"KYTY_HLX_PROTON", "/nonexistent"}, {"KYTY_UPSCALER", upscaler}});
		run.notices.Tick();
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler" && f.code == Control::Because::NotSetUp) return f.asked;
		}
		return std::string();
	};
	g_pssr = true;
	CHECK(told("hlx_dlss_e") == Control::UpscalerName(UpscalerKind::HlxDlss) && told("hlx_fsr4").empty());
	g_pssr = false;
}

// A game that shows its picture in a VR headset and makes no packets for it: the upscaler rests, and the player reads why, for as long as that lasts.
PICTURE_TEST(RunTellsOfPacketsInAHeadset) {
	const auto why = [](Run::GameRun& run) {
		std::this_thread::sleep_for(std::chrono::milliseconds(510)); // (the notices look twice a second)
		run.notices.Tick();
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler") return f.code;
		}
		return Control::Because::None;
	};
	g_pssr = g_in_headset = true;
	auto& run = NewRun({{"KYTY_NATIVE_PSSR", "hlx-hdr"}, {"KYTY_UPSCALER", "hlx_fsr4"}});
	CHECK(why(run) == Control::Because::VrHeadset);
	g_in_headset = false;
	CHECK(why(run) == Control::Because::FirstScene);
	g_pssr = false;
}

// Every generator that reads guides works on the packets of a game's PSSR; the scene's own field of view is looked for only for one that wants it.
PICTURE_TEST(RunGeneratorsOnPackets) {
	for (const bool pssr: {false, true}) {
		g_pssr    = pssr;
		auto& run = NewRun({{"KYTY_NATIVE_PSSR", "hlx-hdr"}});
		for (const auto& m: FrameGen::kModes) {
			run.choices.Change([&](Control::Choices& c) { c.framegen = m.mode; });
			CHECK(run.guides.Chosen().maker == m.maker && run.guides.Chosen().dynamic == m.dynamic);
			CHECK(run.guides.ForPackets() == (pssr && m.maker != FrameGen::Maker::None));
			CHECK(run.guides.WantsLiveFov() == (pssr && (m.maker == FrameGen::Maker::Fsr3 || m.maker == FrameGen::Maker::Helix)));
		}
	}
	g_pssr = false;
}

// What the player reads of frame generation is its last state, whichever thread changed it: there is no memory for it, then it is off.
PICTURE_TEST(RunTellsTheLastState) {
	auto&      run    = NewRun({});
	const auto waits  = [] {
        const auto all = Control::RunningFallbacks().All();
        return std::any_of(all.begin(), all.end(), [](const auto& f) { return f.row == "framegen_pause" || f.row == "framegen"; });
	};
	MemoryIs(kNone);
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	(void)run.guides.Stage().GuidesFor({3840, 2160}); // (a frame that could have guides: the question is asked)
	for (int i = 0; i < 200 && !waits(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	CHECK(waits());
	for (int i = 0; i < 100; i++) {
		std::thread other([&] { run.changes.SetFrameGen(FrameGenMode::Fsr3); });
		run.guides.Stage().Choose({});
		other.join();
	}
	run.changes.SetFrameGen(FrameGenMode::Off);
	std::this_thread::sleep_for(std::chrono::milliseconds(300)); // (the stage has looked once more)
	CHECK(!waits());
	MemoryIs(kPlenty);
}

// A start lays the images out while the translator looks what they are: it finds none until the upscaler runs. (Here no server comes up, so it never does.)
PICTURE_TEST(RunStartsWhileRecordLooks) {
	auto& run = NewRun({});
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	std::atomic<bool> over {false};
	bool              none = true;
	std::thread       record([&] {
        while (!over) {
            const auto& images = run.upscaler.Images();
            none               = none && images.region[Adapters::kColor].w == 0 && !images.output_as_target;
        }
	});
	auto& session = run.upscaler.Session();
	int   starts  = 0;
	for (int i = 0; i < 20; i++) {
		const auto asked = run.upscaler.Ask({}, {.chosen = true, .checked = true, .run = session.Now()});
		starts += asked == Adapters::Admission::Starts ? 1 : 0;
		while (session.Now().phase == Upscale::Phase::Starting) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		CHECK(session.Now().phase == Upscale::Phase::Failed);
		session.NewAttempt();
	}
	over = true;
	record.join();
	CHECK(starts == 20 && none);
}

// RECORD notes a draw while VideoOut's line about a flip is written.
PICTURE_TEST(RunFlipsAreFreeForTheLog) {
	auto& flips = NewRun({}).flips;
	for (int i = 0; i < 599; i++) (void)flips.FrameOf(0x1000, 0); // (a line at the 600th)
	PictureTests::Meanwhile other([&] { (void)flips.FrameOf(0x1000, 0); });
	(void)flips.FrameOf(0x1000, 0);
	CHECK(other.AtOnce(1));
}

// ---- With an upscaler ----
namespace {
// While it is there the time goes kPace times as fast for everybody: whoever asks MonoSec(), or counts looks that are MonoSpan() apart, waits as long as ever by it.
// What a test waits for at most (Soon, Packets::Until) goes by it as well: nothing may take longer than in real time. The time never goes back.
class FastTime {
public:
	static constexpr double kPace = 4;
	FastTime() {
		static constexpr MonoSource kFast {Now, kPace};
		Goes(&kFast);
	}
	~FastTime() {
		static constexpr MonoSource kAsEver {Now};
		Goes(&kAsEver);
	}
	FastTime(const FastTime&)            = delete;
	FastTime& operator=(const FastTime&) = delete;

private:
	struct Time {
		std::mutex mutex;
		double     pace = 1, real = 0, time = 0; // the last two: when this pace began
		double     Now(double now) const { return time + (now - real) * pace; }
	};
	static Time& Of() { // (never freed: threads of a run go on until the program ends)
		static auto& time = *new Time;
		return time;
	}
	static double Real() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	static double Now() {
		std::lock_guard lock(Of().mutex);
		return Of().Now(Real());
	}
	static void Goes(const MonoSource* source) {
		{
			auto&           t = Of();
			std::lock_guard lock(t.mutex);
			const double    now = Real();
			t.time = t.Now(now), t.real = now, t.pace = source->pace;
		}
		MonoSetSource(source);
	}
};
template <class Done>
bool Soon(Done done, int ms = 8000) {
	for (int i = 0, most = static_cast<int>(MonoSpan(ms).count()); i < most && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}
// A frame as its TAA shows it, all of it at the size the title renders at.
Adapters::CapturedFrame TaaFrame() {
	Adapters::CapturedFrame s;
	constexpr Size          kRender {2560, 1440};
	const auto              image = [&](unsigned role, uint32_t format) {
        s.res[role] = {.t = Gpu::LinearTexture(0x4000000000ull + role * 0x10000000ull, kRender.w, kRender.h, format), .present = true};
	};
	image(Adapters::kColor, Gpu::kRgba16f);
	image(Adapters::kDepth, Gpu::kR32f);
	image(Adapters::kMotion, Gpu::kRg16f);
	image(Adapters::kOutput, Gpu::kRgba16f);
	s.stage      = 4;
	s.n.render   = kRender;
	s.n.output   = kRender;
	s.n.frame_ms = 25;
	s.n.jitter[0] = std::numeric_limits<float>::quiet_NaN(); // (no server gets such a number)
	return s;
}
// The player chooses Kyty's FSR 3.1, and a frame asks for its start.
void Starts(Run::GameRun& run) {
	FakeBoard::g_server.there = true;
	FakeBoard::g_server.frames.clear();
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	run.frames.StartWorker();
	CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = run.upscaler.Session().Now()}) == Adapters::Admission::Starts);
}
void Proves(Run::GameRun& run) { // the check of its first frames passes
	for (int i = 0; i < Adapters::LiveCheck::kPasses; i++) run.title.Complete(TaaFrame());
	CHECK(run.title.Verified());
}
const std::string kWaits = Control::WhyText({Control::Because::Memory});
struct AllLines { // of the log, from all threads
	AllLines() {
		Set("");
		LogSetSink([](const char* line) {
			std::lock_guard lock(g_lines_mutex);
			g_lines += line;
		});
	}
	~AllLines() { LogSetSink(nullptr); }
	AllLines(const AllLines&)            = delete;
	AllLines& operator=(const AllLines&) = delete;
	[[nodiscard]] bool Any(const char* part) const {
		std::lock_guard lock(g_lines_mutex);
		return g_lines.find(part) != std::string::npos;
	}

private:
	static void Set(const char* to) {
		std::lock_guard lock(g_lines_mutex);
		g_lines = to;
	}
	inline static std::mutex  g_lines_mutex;
	inline static std::string g_lines;
};
void Leaves(Run::GameRun& run) { // the player goes back to the game's own: nobody looks for room any more
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
}
std::string RowOfUpscaler(Run::GameRun& run) { // as the player reads it: what runs instead, and why; empty: it runs as asked, or nothing is said yet
	std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (a tick does something every half second)
	run.notices.Tick();
	for (const auto& f: Control::RunningFallbacks().All()) {
		if (f.row == "upscaler") return f.running + ": " + f.why;
	}
	return {};
}
} // namespace

// The server's first frame is a trial on the start's thread, in the sizes that the game's first one will have: it is upscaled at the last pass, though this title's
// TAA writes at the render size. Meanwhile nothing runs. Then the game's first frame begins a history of its own.
PICTURE_TEST(RunTriesTheUpscalerFirst) {
	auto& run                       = NewRun({});
	auto& session                   = run.upscaler.Session();
	FakeBoard::g_server.holds_trial = true;
	g_sharpen = 7;
	Starts(run);
	CHECK(Soon([] { return FakeBoard::g_server.Frames().size() == 1; }));
	(void)run.upscaler.TakeHistoryBegins(); // (the choice has asked for one too)
	CHECK(session.Now().phase == Upscale::Phase::Starting && run.upscaler.Images().region[Adapters::kColor].w == 0 && run.frames.StageFacts().upscaler_ahead);
	FakeBoard::g_server.holds_trial = false;
	CHECK(Soon([&] { return session.Running(); }) && !run.frames.StageFacts().upscaler_ahead && FakeBoard::g_images == 6);
	CHECK(run.upscaler.TakeHistoryBegins());
	const auto trial = FakeBoard::g_server.Frames().front();
	CHECK(trial.id == 0 && trial.reset == 1 && trial.rw == 2560 && trial.rh == 1440 && trial.ow == 3840 && trial.oh == 2160);
	CHECK(trial.frame_ms == 25 && trial.jitter[0] == 0 && trial.sharpen == 1 && trial.sharpness == 0.7f);
	auto later = TaaFrame(); // a last pass's frame has the upscaler's own image for its output
	later.res[Adapters::kOutput].t = Gpu::LinearTexture(0x5000000000ull, 3840, 2160, Gpu::kRgba16f);
	Adapters::SetExtents(later);
	const auto n = run.upscaler.NumbersOf(later);
	CHECK(n.render == Size(2560, 1440) && n.output == Size(3840, 2160));
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }) && FakeBoard::g_images == 0);

	FakeBoard::g_server.trial_status = Upscale::Wire::kStatusNoRoom; // the network does not fit after all
	Starts(run);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && session.Now().no_room && FakeBoard::g_images == 0);
	CHECK(FakeBoard::g_server.ended == FakeBoard::g_server.started);
	FakeBoard::g_server.trial_status = 0;
	Leaves(run);
}

namespace {
// RECORD's hand to the frame worker, without a game's pass for it. (An explicit instantiation may name a private member.)
Run::InFlight& FlightOf(Run::Frames& f);
template <auto Flight>
struct OpenFrames {
	friend Run::InFlight& FlightOf(Run::Frames& f) { return f.*Flight; }
};
template struct OpenFrames<&Run::Frames::flight_>;
Adapters::Taa::UpscaledSizes& UpscaledOf(Run::Frames& f);
template <auto Upscaled>
struct OpenUpscaled {
	friend Adapters::Taa::UpscaledSizes& UpscaledOf(Run::Frames& f) { return f.*Upscaled; }
};
template struct OpenUpscaled<&Run::Frames::upscaled_>;
void Owes(Run::GameRun& run, uint64_t id) {
	auto s         = std::make_shared<Adapters::CapturedFrame>(TaaFrame());
	s->id          = id;
	s->n.jitter[0] = 0;
	Adapters::SetExtents(*s);
	FlightOf(run.frames).Owe(s);
}
void GpuMarks(Run::GameRun& run, Upscale::ImageWork work, uint64_t id) { // it is through the frame's work with the upscaler's images
	if (const uint64_t at = run.upscaler.ImagesDoneAt(work, id); at != 0) {
		__atomic_store_n(reinterpret_cast<uint32_t*>(run.page.Page().Cpu() + (at - run.page.Page().Va())), static_cast<uint32_t>(id), __ATOMIC_RELEASE);
	}
}
bool Opens(Run::GameRun& run, uint64_t id) { // its gate, looked at as the translator does
	auto& word = const_cast<uint32_t&>(FlightOf(run.frames).Worker().GateWords()[id % Gpu::kSlots]);
	return Soon([&] { return std::atomic_ref<uint32_t>(word).load(std::memory_order_acquire) == id; });
}
} // namespace

// The GPU never gets to a frame that a pass in place asked for: the upscaler does not see it, so the next one begins a new history, and only that.
PICTURE_TEST(RunBeginsAHistoryBehindAFrameNeverReached) {
	auto& run = NewRun({});
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }));
	for (const auto& [id, reached, reset]: {std::tuple {1ull, true, 1}, {2ull, true, 0}, {3ull, false, 0}, {4ull, true, 1}, {5ull, true, 0}}) {
		if (!reached) run.upscaler.UsesImages(Upscale::ImageWork::Frame, id);
		Owes(run, id);
		run.frames.InputsPassed(id, reached);
		CHECK(Opens(run, id));
		const auto last = FakeBoard::g_server.Frames().back();
		CHECK(reached ? last.id == id && static_cast<int>(last.reset) == reset : last.id == id - 1);
	}
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }) && FakeBoard::g_images == 6); // (frame 3 may still write them: they stay)
	GpuMarks(run, Upscale::ImageWork::Frame, 3); // the GPU has got through it after all
	CHECK(Soon([] { return FakeBoard::g_images == 0; }));
}

// RECORD throws every third frame away while the worker has it recorded ahead, and owes it again under its number: each gate opens once, and a stop waits for nobody.
PICTURE_TEST(RunTakesFramesBack) {
	auto& run = NewRun({{"KYTY_HLX_PRERECORD", "1"}});
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }));
	for (uint64_t id = 1; id <= 60; id++) {
		std::shared_ptr<Run::Written> written;
		Owes(run, id);
		if (id % 3 == 0) {
			Run::WrittenNow(&written)->frames.push_back({.id = id, .before = nullptr});
			if (id % 2 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (now before the worker looks at it, now behind)
			run.frames.TakeBack(*written);
			CHECK(run.frames.StageFacts().upscaler_ahead == false && FlightOf(run.frames).Worker().Find(id) == nullptr);
			Owes(run, id);
		}
		run.frames.BufferEnds();
		run.frames.InputsPassed(id, true);
		CHECK(Opens(run, id));
		CHECK(FakeBoard::g_server.Frames().back().id == id);
	}
	Owes(run, 61);
	std::shared_ptr<Run::Written> last;
	Run::WrittenNow(&last)->frames.push_back({.id = 61, .before = nullptr});
	run.frames.TakeBack(*last);
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }) && FakeBoard::g_images == 0); // (not the 30 s of a lost end mark)
}

// The route is open, and the game runs its own TAA instead, for longer than a moment: the row says so. Its TAA is not taken for an upscaling meanwhile.
PICTURE_TEST(RunSaysWhenTheGameSkipsItsPssr) {
	Run::RunsFor own;
	CHECK(own.Seconds(10) == 0);
	for (double t = 10; t < 13; t += 0.5) own.Seen(t);
	CHECK(own.Seconds(13) == 2.5 && own.Seconds(14) == 0);
	own.Seen(20);
	CHECK(own.Seconds(20) == 0); // begun again

	static std::atomic<double> later;
	later = 0;
	MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + later; });
	const uint64_t taa = PictureTests::FakeShader(1, 0x95523d71c04a6522ull); // (the profile's)
	g_pssr             = true;
	auto& run          = NewRun({{"KYTY_NATIVE_PSSR", "hlx-hdr"}, {"KYTY_UPSCALER", "fsr3"}, {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}}, "PPSA01341", false);
	for (int i = 0; i < 12; i++) later = later + 0.5, run.frames.PacketDispatch(taa, 0);
	CHECK(run.frames.OwnTaaSeconds() > 5);
	CHECK(RowOfUpscaler(run).find("Game: The game doesn't use PSSR") == 0);
	g_pssr = false; // without the route nobody looks
	later  = later + 60;
	run.frames.PacketDispatch(taa, 0);
	CHECK(run.frames.OwnTaaSeconds() == 0);
	MonoSetSource(nullptr);
}

// The upscaler's server is up and the game goes on without giving it a frame: the player does not read that it runs, nor what it costs.
PICTURE_TEST(RunTellsThatNoFrameComes) {
	static std::atomic<double> later;
	later = 0;
	MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + later; });
	const uint64_t taa   = PictureTests::FakeShader(1, 0x95523d71c04a6522ull); // (the profile's)
	const auto     flips = [taa](Run::GameRun& run, int n, bool asks) {
		for (int i = 0; i < n; i++) {
			if (asks) run.frames.TaaIndirect(taa, false);
			run.frames.FlipPassed();
		}
	};
	const std::string scene = "Game: " + Control::WhyText({Control::Because::NoScene}), unusable = "Game: " + Control::WhyText({Control::Because::SceneUnusable});
	auto&             run   = NewRun({{"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}}, "PPSA01341");
	run.title.RunsCode(Run::Title::Code::Profiled);
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }));
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Soon([&] { return run.upscaler.LastMs() > 0; }));
	flips(run, 59, false);
	later = 100; // (the game stands still, under Kyty's menu)
	CHECK(RowOfUpscaler(run).empty() && run.notices.Line().find("Upscaler ") != std::string::npos);
	flips(run, 100, false);
	CHECK(RowOfUpscaler(run) == scene && run.notices.Line().find("Upscaler ") == std::string::npos && !g_filter_sharpens); // (the next scene's picture is Kyty's)
	flips(run, 1000, true); // its TAA runs, and is none that can be taken
	CHECK(RowOfUpscaler(run) == unusable && g_filter_sharpens);
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	flips(run, 1, false);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }));
	flips(run, 100, false);
	CHECK(RowOfUpscaler(run).empty()); // the time before its start does not count
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	flips(run, 60, false); // none runs, and no frame comes to start one
	later = 200;
	flips(run, 1, false);
	CHECK(RowOfUpscaler(run) == scene);
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	flips(run, 100, false);
	CHECK(RowOfUpscaler(run).empty() && run.frames.Idle().seconds == 0);
	MonoSetSource(nullptr);
}

// The game's time stands while Kyty holds the game, goes on from there, and never goes back, also for one that asks while it is let go.
PICTURE_TEST(RunTimeOfTheGameNeverGoesBack) {
	Run::GameTime time;
	CHECK(time.At(100) == 100);
	time.Flip(100, false), time.Flip(110, true), time.Flip(150, true);
	CHECK(time.At(160) == 110);
	time.Flip(160, false);
	CHECK(time.At(161) == 111);
	time.Flip(170, true), time.Flip(270, false);
	CHECK(time.At(280) == 130);

	std::atomic<double> clock {1000};
	std::atomic<bool>   end {false}, back {false};
	Run::GameTime       shared;
	std::thread         asks([&] {
		for (double last = 0; !end.load();) {
			const double before = clock.load(), now = shared.At(before);
			if (clock.load() != before) continue; // (a hold here is shorter than the question, which none in play is)
			if (now < last) back = true;
			last = now;
		}
	});
	for (int i = 0; i < 200000; i++) { // each hold is 50 s
		shared.Flip(clock.load(), true);
		clock = clock + 50;
		shared.Flip(clock.load(), false);
	}
	end = true;
	asks.join();
	CHECK(!back.load());
}

// Kyty's own menu pauses the game ("Pause in menu"), which shows its last picture on and on: that is no scene without a 3D pass, for however long. What was known
// before stays, and the game's own pause is still told of.
PICTURE_TEST(RunKnowsAPauseOfKytysFromTheGames) {
	static std::atomic<double> later;
	later = 0;
	MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + later; });
	const std::string scene = "Game: " + Control::WhyText({Control::Because::NoScene});
	auto&             run   = NewRun({{"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}}, "PPSA01341");
	const auto        flips = [&run](int seconds, bool held) { // (60 a second)
		g_held = held;
		for (int i = 0; i < seconds * 60; i++) {
			if (i % 60 == 0) later = later + 1;
			run.frames.FlipPassed();
		}
	};
	run.title.RunsCode(Run::Title::Code::Profiled);
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }));
	flips(2, false);
	flips(60, true);
	CHECK(RowOfUpscaler(run).empty());
	later = later + 60; // (the menu is still open, and the game flips no more)
	CHECK(RowOfUpscaler(run).empty());
	flips(2, false); // it closes, and the game's own pause menu stays
	CHECK(RowOfUpscaler(run).empty());
	flips(4, false);
	CHECK(RowOfUpscaler(run) == scene);
	flips(60, true); // the menu over a picture without a scene
	CHECK(RowOfUpscaler(run) == scene);
	g_held = false;
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	MonoSetSource(nullptr);
}

// The round of the title's jitters goes by who makes the picture, not by the choice's word, and by the sizes of the frames that the present run of the upscaler has
// taken: with "auto" the game's own does until its input is proven, then the one that starts by itself; other sizes and another choice in play, both ways; and one
// that has failed is none.
PICTURE_TEST(RunTellsTheRoundOfTheJitters) {
	const auto round = [](Run::GameRun& run) {
		(void)RowOfUpscaler(run); // (a tick)
		return g_round.load();
	};
	const auto takes = [](Run::GameRun& run, Size render, Size output) { UpscaledOf(run.frames) = {render, output, run.upscaler.Session().Now().generation}; };
	constexpr Size k1080 {1920, 1080}, k1440 {2560, 1440}, k2160 {3840, 2160};
	const Env own_taa = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}};
	const auto start   = [&](const char* upscaler) -> Run::GameRun& {
		Env env = own_taa;
		env.push_back({"KYTY_UPSCALER", upscaler}), env.push_back({"KYTY_UPSCALER_AUTO", "fsr3"});
		auto& run = NewRun(env, "PPSA01341");
		run.title.RunsCode(Run::Title::Code::Profiled);
		return run;
	};
	auto& run = start("auto");
	CHECK(round(run) == 8);
	Proves(run); // (and with that the automatic start comes, on a thread of its own)
	CHECK(Soon([&] { return run.choices.Now().upscaler == UpscalerKind::Fsr3; }) && round(run) == 8 && g_rounds == 0);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }) && round(run) == 8 && g_rounds == 0); // (no frame has shown the sizes)
	takes(run, k1080, k2160);
	CHECK(round(run) == 32 && round(run) == 32 && g_spread && g_rounds == 1 && g_by_kyty == 1);
	takes(run, k1080, k1440);
	CHECK(round(run) == 14);
	takes(run, k1440, k2160);
	CHECK(round(run) == 18 && g_rounds == 3);
	CHECK(run.upscaler.TakeHistoryBegins() && !run.upscaler.TakeHistoryBegins());

	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(round(run) == 8 && !g_spread && g_by_kyty == 0 && Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }) && round(run) == 8 && run.upscaler.TakeHistoryBegins()); // (the sizes were the last run's)
	takes(run, k1080, k2160);
	CHECK(round(run) == 32);

	FakeBoard::g_server.dies = true; // the choice stays, the game's own takes over
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Failed; }));
	CHECK(run.choices.Now().upscaler == UpscalerKind::Fsr3 && round(run) == 8 && g_by_kyty == 0);
	Leaves(run);

	CHECK(round(start("game")) == 8 && round(start("fsr3")) == 8 && g_rounds == 0);
}

namespace {
struct Helper { // somebody else's, at the end of a socket
	const std::string path = "/tmp/kyty-run-tests-" + std::to_string(getpid()) + ".sock";
	const OwnedFd     listens {socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0)};
	std::thread       serves;
	Helper() {
		sockaddr_un at {};
		at.sun_family = AF_UNIX;
		std::strncpy(at.sun_path, path.c_str(), sizeof(at.sun_path) - 1);
		unlink(path.c_str());
		CHECK(bind(listens.Get(), reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && listen(listens.Get(), 1) == 0);
	}
	void Serves() { // the next that connects
		FakeBoard::g_server.started++;
		serves = std::thread([this] { FakeBoard::Serve(OwnedFd(accept(listens.Get(), nullptr, nullptr))); });
	}
	~Helper() {
		if (serves.joinable()) serves.join();
		unlink(path.c_str());
	}
};
} // namespace

// HLX DLSS makes its network for one size, and the game changes its own in play. The frame of another size goes without, as those after it, and none of them has a
// gate; its network is built meanwhile, once, and then the frames are taken again. Somebody else's helper stands for the program.
PICTURE_TEST(RunBuildsWhileTheGameGoesOn) {
	Helper helper;
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_HLX_SOCKET", helper.path}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	FakeBoard::g_server.frames.clear();
	run.changes.Apply({.upscaler = UpscalerKind::HlxDlss});
	run.frames.StartWorker();
	CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
	helper.Serves();
	CHECK(Soon([&] { return session.Running(); }) && FakeBoard::g_server.Frames().size() == 1);
	const auto of_size = [](uint32_t w, uint32_t h) {
		auto s     = TaaFrame();
		s.n.render = {w, h};
		return s;
	};
	(void)run.upscaler.TakeHistoryBegins();
	CHECK(run.upscaler.ReadyFor(TaaFrame()) && session.Running());

	FakeBoard::g_server.holds_trial = true;
	CHECK(!run.upscaler.ReadyFor(of_size(1920, 1080)) && !session.Running() && session.Builds() && !run.frames.StageFacts().upscaler_ahead);
	CHECK(run.upscaler.Images().region[Adapters::kColor].w != 0); // (frames that are owed still work with them)
	CHECK(Soon([] { return FakeBoard::g_server.Frames().size() == 2; }));
	CHECK(run.upscaler.Ask(of_size(1920, 1080), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::No);
	CHECK(RowOfUpscaler(run).empty()); // (it is not worth a word yet)
	FakeBoard::g_server.holds_trial = false;
	CHECK(Soon([&] { return session.Running(); }) && run.upscaler.TakeHistoryBegins());
	const auto built = FakeBoard::g_server.Frames().back();
	CHECK(built.id == 0 && built.rw == 1920 && built.rh == 1080 && built.reset == 1 && built.backend == Upscale::Wire::kBackendHlxDlss);
	CHECK(run.upscaler.ReadyFor(of_size(1920, 1080)) && !run.upscaler.SizeMoves());

	CHECK(!run.upscaler.ReadyFor(TaaFrame())); // back after one frame: once more at once, and then not any more
	CHECK(Soon([&] { return session.Running(); }) && FakeBoard::g_server.Frames().size() == 3);
	for (uint32_t i = 0; i < 20; i++) CHECK(!run.upscaler.ReadyFor(of_size(1000 + 8 * i, 600)) && session.Running());
	CHECK(run.upscaler.SizeMoves() && FakeBoard::g_server.Frames().size() == 3);
	CHECK(RowOfUpscaler(run) == "Game: " + Control::WhyText({Control::Because::SizeMoves}));
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }));
}

// With a file to wait for, no frame is taken before it is there; it is removed, and each time that many frames in a row are.
PICTURE_TEST(RunDumpsWaitForAFile) {
	const auto file = std::filesystem::temp_directory_path() / ("kyty-run-dump-when-" + std::to_string(getpid()));
	std::filesystem::remove(file);
	Control::Diagnostics wanted;
	wanted.dump_count = 3;
	wanted.dump_every = 1;
	wanted.dump_when  = file.string();
	Run::DumpTurns turns(wanted);
	for (uint64_t id = 1; id <= 5; id++) CHECK(turns.Take(id) == -1);
	for (const uint64_t from: {6u, 20u}) {
		std::ofstream(file).put('1');
		for (uint64_t i = 0; i < 8; i++) CHECK(turns.Take(from + i) == (i < 3 ? static_cast<int>(i) : -1) && !std::filesystem::exists(file));
	}
}

// Dumps beside an upscaler: its start makes the buffer for them, and a frame that was copied there becomes files. Without the buffer the log says why there are none.
PICTURE_TEST(RunDumpsBesideAnUpscaler) {
	const auto folder = std::filesystem::temp_directory_path() / ("kyty-run-dumps-" + std::to_string(getpid()));
	std::filesystem::create_directory(folder);
	static std::atomic<int> refused;
	refused = 0;
	LogSetSink([](const char* line) { refused += std::string_view(line).find("dump_refused") != std::string_view::npos ? 1 : 0; });
	const Env dumps = {{"KYTY_NATIVE_UPSCALER_DUMP_COUNT", "2"}, {"KYTY_NATIVE_UPSCALER_DUMP_EVERY", "7"}, {"KYTY_NATIVE_UPSCALER_DUMP_DIR", folder.string()}};
	for (const bool memory: {false, true}) {
		auto& run     = NewRun(dumps);
		auto& session = run.upscaler.Session();
		if (!memory) CHECK(run.page.Open()), PictureTests::FakeKfd::The().refuse = true;
		Starts(run);
		CHECK(Soon([&] { return session.Running(); }) && (run.upscaler.Staging().Cpu() != nullptr) == memory);
		const auto& planes = run.upscaler.Images().region;
		auto        frame  = TaaFrame();
		Adapters::SetExtents(frame);
		for (auto& d: frame.dims) d = {std::min(d[0], 64u), std::min(d[1], 32u)};
		if (memory) { // (the GPU has copied the depth)
			auto* depth = reinterpret_cast<float*>(run.upscaler.Staging().Cpu() + planes[Adapters::kDepth].offset);
			std::fill_n(depth, planes[Adapters::kDepth].pitch * 32, 0.5f);
		}
		Run::DumpTurns turns(run.title.Switches().diagnostics);
		Run::Dumps     writes(run.title.Switches().diagnostics, run.upscaler);
		int            taken = 0;
		for (uint64_t id = 1; id <= 30; id++) {
			frame.id   = id;
			frame.dump = turns.Take(id);
			CHECK((frame.dump >= 0) == (id == 1 || id == 7) && (frame.dump < 0 || frame.dump == taken++));
			turns.TakeBack(frame.dump); // (its commands are thrown away: it is chosen again)
			CHECK(turns.Take(id) == frame.dump);
			if (frame.dump >= 0) writes.Of(frame);
		}
		const auto file = folder / "inv0007_r_input_depth.pfm";
		CHECK(refused == 1 && Soon([&] { return std::filesystem::exists(file) && std::filesystem::file_size(file) == 14 + 64 * 32 * 12; }, memory ? 8000 : 100) == memory);
		const auto files = [&] { return std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()); };
		if (memory) {
			CHECK(Soon([&] { return files() == 8; })); // colour, depth, motion and output of two frames
			std::ifstream     in(file, std::ios::binary);
			std::vector<char> all(14 + 12);
			float             first = 0;
			in.read(all.data(), static_cast<std::streamsize>(all.size()));
			std::memcpy(&first, &all[14], sizeof(first));
			CHECK(first == 0.5f);
		}
		run.upscaler.AskStop();
		CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }));
	}
	LogSetSink(nullptr);
	std::filesystem::remove_all(folder);
}

// The system runs short in play: frame generation gives its memory back first, then the upscaler. The player reads that it waits, and nothing starts while there is
// too little.
PICTURE_TEST(RunGivesWay) {
	const Env kNoCalibration = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}};
	auto&     run        = NewRun(kNoCalibration, "PPSA01341");
	auto&     session    = run.upscaler.Session();
	auto&     stage      = run.guides.Stage();
	run.upscaler.GameMemory().SetRanges({{0x7000000000ull, 0x7000000000ull + (253ull << 20u)}});
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }) && run.upscaler.GameMemory().Away()); // (lent meanwhile)
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	CHECK(Soon([&] { (void)stage.GuidesFor({3840, 2160}); return stage.Runs(); }));
	UpscaledOf(run.frames) = {{1920, 1080}, {3840, 2160}, session.Now().generation};
	CHECK(RowOfUpscaler(run).empty() && g_round == 32 && g_spread && g_by_kyty == 1);

	MemoryIs({.available = 20, .swappable = 110}); // (at the first look; what lasts for 3 s is tested in picture_tests)
	CHECK(Soon([&] { return !stage.Runs(); }) && stage.Now().state == FrameGen::State::Paused);
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	CHECK(stage.Holds() && session.Running()); // the GPU may still use the guides, and the upscaler waits for the memory that they are
	CHECK(Soon([&] { stage.FlipPassed(); return !stage.Holds(); }));
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }));
	CHECK(session.Now().no_room && FakeBoard::g_images == 0 && FakeBoard::g_server.ended == FakeBoard::g_server.started);
	CHECK(RowOfUpscaler(run).empty()); // it is not known yet what runs instead
	CHECK(g_round == 8 && !g_spread && g_by_kyty == 0); // but it is not Kyty's: the title's TAA has its own jitters and pattern at once

	auto& own = run.upscaler.GameMemory();
	MemoryIs({.available = 224 + 63});
	run.upscaler.GiveGameMemoryBack(); // (a frame of the game's asks for it)
	CHECK(Soon([&] { return own.Short(); }) && own.Away()); // it would bring the lack back
	CHECK(RowOfUpscaler(run) == std::string(Control::kPlainScaling) + ": " + kWaits);
	MemoryIs({.available = 224 + 64});
	CHECK(Soon([&] { run.upscaler.GiveGameMemoryBack(); return !own.Away(); }));
	CHECK(RowOfUpscaler(run) == "Game: " + kWaits);
	const int starts = FakeBoard::g_server.started;
	for (int i = 0; i < 50; i++) {
		CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) != Adapters::Admission::Starts);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	CHECK(FakeBoard::g_server.started == starts);
	run.changes.SetFrameGen(FrameGenMode::Off);
	Leaves(run);

	auto& unguarded = NewRun({{"KYTY_HLX_MEMORY_GUARD", "0"}});
	MemoryIs({.available = 20});
	Starts(unguarded);
	CHECK(Soon([&] { return unguarded.upscaler.Session().Running(); }));
	std::this_thread::sleep_for(std::chrono::milliseconds(1000));
	CHECK(unguarded.upscaler.Session().Running());
	unguarded.upscaler.AskStop();
	CHECK(Soon([&] { return unguarded.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
}

// The profile's passes are not the ones that this version of the game draws with, so no frame has a picture without HUD: the player reads it, and the log names
// the pass that was met. Not of a game that has had one, nor soon of one whose last pass is known: its HUD may be off for a while.
PICTURE_TEST(RunTellsOfAnUnknownHud) {
	constexpr uint64_t kSdr = 0xff9ad6962ce37a33, kHdrLast = 0x7012ebb0c0343d64, kHudBlend = 0xb5196ef797c3effc, kOther = 0xabc;
	struct Case {
		bool                  hdr;
		std::vector<uint64_t> drawn;      // the pixel shaders of its draws into the display, by their hash
		uint32_t              told_after; // frames; 0: never
		bool                  picture = false; // one frame has had one
	};
	const Case cases[] = {{false, {kOther}, 240}, {true, {kOther}, 240}, {true, {kHdrLast, kOther}, 9000}, {true, {kHdrLast, kHudBlend}, 240}, {false, {kSdr, kOther}, 240},
	                      {false, {kSdr}, 0, true}, {true, {kOther}, 0, true}};
	for (const Case& c: cases) {
		auto& run = NewRun({{"KYTY_UPSCALE_PRESET", ""}});
		run.title.ReadCalibration();
		run.title.ToldHdr(c.hdr);
		auto& stage  = run.guides.Stage();
		auto& images = run.guides.Images();
		run.changes.SetFrameGen(FrameGenMode::Fsr3);
		CHECK(Soon([&] { (void)stage.GuidesFor({3840, 2160}); return stage.Runs(); }) && run.hud.Wanted());
		const PictureTests::LogLines log;
		std::vector<uint32_t>        words;
		uint64_t                     frame = 0;
		const auto                   play  = [&](uint32_t frames) { // with the draws of each
			for (uint32_t i = 0; i < frames; i++) {
				const int set = images.sets.Reserve(++frame);
				images.sets.Record({.seq = frame, .set = set}, {});
				images.sets.Complete(set);
				for (size_t n = 0; n < c.drawn.size(); n++) {
					const uint64_t shader = PictureTests::FakeShader(static_cast<unsigned>(n), c.drawn[n]);
					(void)run.hud.CopyScene(shader, nullptr, 0, words);
					(void)run.hud.IsPass(shader);
					(void)run.hud.SaveScene(shader, {.base = 0x730000000, .size = {3840, 2160}, .format = 7}, words);
				}
				FrameGen::GuideFrame guides;
				CHECK(run.guides.Take(0, frame, &guides, frame));
				run.guides.Release(guides.set);
			}
		};
		using Control::HudMiss;
		if (c.picture) {
			play(1);
			CHECK(run.hud.CopyDisplay({.base = 0x740000000, .width = 3840, .height = 2160, .tile = 27, .format = Adapters::Hud::kChannelLayout8888}, words));
		}
		play(c.told_after != 0 ? c.told_after - 1 : 10000);
		CHECK(run.hud.Miss() == HudMiss::None && !log.Any("hudless_unknown"));
		if (c.told_after == 0) {
			run.changes.SetFrameGen(FrameGenMode::Off); // (its stage's thread goes on, and would tell of itself in another test)
			continue;
		}
		play(1);
		CHECK(run.hud.Miss() == HudMiss::NotKnown && run.hud.Miss() == HudMiss::NotKnown);
		CHECK(log.Any(c.drawn.back() == kOther ? "\"display_pass\":\"0x0000000000000abc\"" : "\"display_pass\":\"0xb5196ef797c3effc\""));
		CHECK(log.Any(c.hdr ? "\"hdr\":1" : "\"hdr\":0") && log.Any(c.drawn.front() == kOther ? "\"last_pass_seen\":0" : "\"last_pass_seen\":1"));
		std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (a tick does something every half second)
		run.notices.Tick();
		const auto all = Control::RunningFallbacks().All();
		CHECK(std::any_of(all.begin(), all.end(), [](const auto& f) { return f.row == "framegen_hud" && f.code == Control::Because::HudUnknown; }));
		run.changes.SetFrameGen(FrameGenMode::Off);
		CHECK(run.hud.Miss() == HudMiss::None);
	}
}

// The menu asks what is chosen before the loader has written the render size into the game's mode table. The answer of then is not the one that stays.
PICTURE_TEST(RunWaitsForTheWrittenSize) {
	const Env env = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                 {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALE_OUTPUT", "1080"}, {"KYTY_UPSCALER_RR_COMPOSITE", "1"}, {"KYTY_UPSCALER", "fsr3"}};
	g_mode_sizes = std::nullopt;
	auto& run    = NewRun(env, "PPSA01341");
	CHECK(run.choices.Offered() && !run.title.SizesKnown() && !run.title.SizedAtStart() && run.choices.Now().upscaler == UpscalerKind::Game);
	(void)run.notices.Line();
	g_mode_sizes = Run::Emulator::ModeSizes {.levels = {.first = 20}, .width = 1280, .height = 720};
	CHECK(run.choices.Offered() && run.title.SizesKnown() && run.title.SizedAtStart());
	CHECK(run.choices.Now().upscaler == UpscalerKind::Fsr3 && run.choices.Now().level == 20 && run.choices.UpscalesAtLastPass());
	CHECK(run.choices.LinesWith(run.choices.Now()) == 1080);
	g_mode_sizes.emplace();
	CHECK(run.title.Written().Now() == 20); // (written once a start)
}

// PPSA01341 at its default: the TAA writes 1440 lines, which the game's last pass stretches, and the upscaler takes that TAA's place. What is asked for is what the
// images for 1440 lines take (G236: 444 were asked for and 237 came back), at the choice and at the start; so is what the menu counts.
PICTURE_TEST(RunCountsWhatItLaysOut) {
	const Env  k1440   = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"},
	                      {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALE_OUTPUT", "1440"}};
	auto&      run     = NewRun(k1440, "PPSA01341");
	auto&      session = run.upscaler.Session();
	const long takes   = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440), at_4k = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 2160);
	CHECK(takes == 334 && at_4k == 444);
	const auto asked = [&](UpscalerKind up) { return run.choices.LinesWith({.upscaler = up, .output_h = 1800}); };
	CHECK(asked(UpscalerKind::Fsr3) == 2160 && run.choices.PassLines() == 0); // (no frame has come)
	Proves(run);
	run.choices.OutputIs(TaaFrame().n.output); // (what a frame of the TAA says)
	CHECK(asked(UpscalerKind::Fsr3) == 1440 && asked(UpscalerKind::Game) == 1440 && run.choices.PassLines() == 1440);
	MemoryIs({.available = takes + 64});
	Starts(run);
	CHECK(run.choices.Now().upscaler == UpscalerKind::Fsr3 && !run.changes.Refused());
	CHECK(Soon([&] { return session.Now().phase != Upscale::Phase::Starting; }) && session.Running() && !session.Now().no_room);
	CHECK(run.upscaler.Images().region[Adapters::kOutput].h == 1440 && run.upscaler.Images().region[Adapters::kColor].h == 1440);
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }));

	MemoryIs({.available = takes + 63}); // and not a MiB less
	Starts(run);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && session.Now().no_room);
	Leaves(run);

	// Where it works at the last pass (PPSA38500 at a preset) its picture is 4K, or what the player asks for; the TAA's own output is the render size there.
	auto& last = NewRun({});
	last.choices.OutputIs({2560, 1440});
	auto at_1440     = static_cast<Control::Settings>(last.choices.Now());
	at_1440.upscaler = UpscalerKind::Fsr3;
	CHECK(last.choices.LinesWith(at_1440) == 2160 && last.choices.PassLines() == 0);
	at_1440.output_h = 1440;
	CHECK(last.choices.LinesWith(at_1440) == 1440);
	at_1440.level = Titles::LevelOfSize({2944, 1656}); // (an upscaler makes no picture smaller)
	CHECK(last.choices.LinesWith(at_1440) == 2160);
}

// The same title: "Upscale to" 1440 is what the TAA's place gives anyway, so nothing is said against it; 1800 would come to nothing, which is said once a frame has
// shown the TAA's height. What the upscaler makes is known from its first picture until it is gone.
PICTURE_TEST(RunSaysWhatItMakes) {
	const auto with = [](const char* output) -> Run::GameRun& {
		return NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"},
		               {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALER", "fsr3"}, {"KYTY_UPSCALE_OUTPUT", output}}, "PPSA01341");
	};
	const auto told = [](Run::GameRun& run) { return run.notices.Line().find("Upscale to needs") != std::string::npos; };
	auto&      other = with("1800");
	CHECK(!told(other));
	other.choices.OutputIs(TaaFrame().n.output);
	CHECK(told(other));
	auto& run = with("1440");
	CHECK(!told(run));
	run.choices.OutputIs(TaaFrame().n.output);
	CHECK(!told(run));

	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }) && run.upscaler.MadeLines() == 0);
	auto frame = TaaFrame();
	Adapters::SetExtents(frame);
	run.upscaler.Served(frame, run.upscaler.NumbersOf(frame).output, 2.0f);
	CHECK(run.upscaler.MadeLines() == 1440);
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }) && run.upscaler.MadeLines() == 0);
}

// PPSA26344's margins (ip-s0-rmbk2-025733): with the upscaler 87 MiB are available, without it and with the game's own memory still lent 247, which is less than the
// table counts for a start. It ran in that memory, so it starts there again: the player has chosen another size, or the game has.
PICTURE_TEST(RunStartsAgainWhereItRan) {
	const Env kNoCalibration = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}};
	auto&      run     = NewRun(kNoCalibration, "PPSA01341");
	auto&      session = run.upscaler.Session();
	const long counted = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440);
	run.upscaler.GameMemory().SetRanges({{0x7000000000ull, 0x7000000000ull + (253ull << 20u)}});
	Proves(run);
	FakeBoard::g_server.takes   = counted - 80;
	FakeBoard::g_server.swapped = 20; // (the next one takes that too at first)
	g_own_takes               = 167;
	MemoryIs({.available = counted - 80 + 87, .swappable = 62, .swap_free = 30000});
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }) && Memory::ReadSystemMemory(true).available == 87 + 20);
	session.FrameOk();
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }) && run.upscaler.GameMemory().Away());
	CHECK(Memory::Judge(Memory::ReadSystemMemory(true), counted, 0) == Memory::Room::NoMemory);
	CHECK(run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440) == counted - 80 && run.upscaler.NeedMiB(UpscalerKind::Hlx, 1440, 1440) == 477);
	CHECK(run.upscaler.RoomFor(UpscalerKind::Fsr3, 1440, 1440, 0) == Memory::Room::Fits && run.upscaler.RoomFor(UpscalerKind::HlxDlss, 1440, 1440, 0) != Memory::Room::Fits);
	Starts(run);
	CHECK(Soon([&] { return session.Now().phase != Upscale::Phase::Starting; }) && session.Running() && !session.Now().no_room);
	session.FrameOk();
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Off; }));

	// The game has grown meanwhile, and this one is refused. Its own upscaler has its memory again, as before all this, though little is left beside it.
	auto& own = run.upscaler.GameMemory();
	MemoryIs({.available = 247, .swappable = 62});
	Starts(run);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && session.Now().no_room && own.Away());
	CHECK(RowOfUpscaler(run).empty()); // (plain scaling, for a moment)
	run.upscaler.GiveGameMemoryBack();
	CHECK(Soon([&] { return !own.Away(); }) && !own.Short() && Memory::ReadSystemMemory(true).available == 80);
	CHECK(RowOfUpscaler(run) == "Game: " + kWaits);
	Leaves(run);
}

// PPSA03671 loads a save: 36 MiB are left, and the server is late with a frame before the three seconds of memory/pressure.h have passed. That is the end for lack of
// memory, not a failure for good: what the server took comes back, the player reads that it waits, and it starts by itself once there is room for what it took,
// ten seconds on end. His choice is the same all the time, and neither the translator nor the menu reads a file meanwhile.
PICTURE_TEST(RunComesBackAfterALoad) {
	const Env  kNoCalibration = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}};
	auto&      run            = NewRun(kNoCalibration, "PPSA01341");
	auto&      session        = run.upscaler.Session();
	const long counted        = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440), took = counted - 90;
	const auto asks           = [&] { return run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}); };
	const AllLines log;
	Proves(run);
	FakeBoard::g_server.takes = took;
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && FakeBoard::g_server.Frames().back().id == 1);

	FakeBoard::g_server.late = true;
	MemoryIs({.available = took + 36});
	const auto began = std::chrono::steady_clock::now();
	for (const uint64_t id: {2, 3, 4}) Owes(run, id);
	for (const uint64_t id: {2, 3, 4}) run.frames.InputsPassed(id, true);
	CHECK(Opens(run, 4) && std::chrono::steady_clock::now() - began < std::chrono::milliseconds(1000)); // one wait of 0.5 s, not one for each frame
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && session.Now().failed == Upscale::FailedAt::Frame);
	CHECK(log.Any("\"why\":\"timeout\"") && !log.Any("upscaler_gives_way") && FakeBoard::g_images == 0);
	CHECK(run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440) == took); // what it took is known from this end
	FakeBoard::g_server.late = false;

	const auto rows = [] {
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler") return f;
		}
		return Control::Fallback {};
	};
	t_looks = 0;
	CHECK(RowOfUpscaler(run) == "Game: " + kWaits && !Control::FallbackLasting(rows()) && rows().asked == Control::UpscalerName(UpscalerKind::Fsr3));
	CHECK(run.choices.Now().upscaler == UpscalerKind::Fsr3 && !run.frames.StageFacts().upscaler_ahead && !run.changes.Refused());
	MemoryIs({.available = took + 127}); // one MiB too little
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	CHECK(asks() == Adapters::Admission::No && !run.frames.StageFacts().upscaler_soon);
	MemoryIs({.available = took + 128});
	const auto room = std::chrono::steady_clock::now();
	CHECK(Soon([&] { return run.frames.StageFacts().upscaler_soon; }, 1000) && session.Now().phase == Upscale::Phase::Waiting); // frame generation lets it go first
	CHECK(Soon([&] { return session.Off(); }, 14000));
	const auto waited = std::chrono::steady_clock::now() - room;
	CHECK(waited > std::chrono::milliseconds(9500));
	CHECK(log.Any("\"event\":\"upscaler_waits\"") && Soon([&] { return log.Any("\"event\":\"upscaler_room_again\""); })); // (the line comes after the change)
	CHECK(run.frames.StageFacts().upscaler_ahead);
	CHECK(asks() == Adapters::Admission::Starts && Soon([&] { return session.Running(); }) && !run.frames.StageFacts().upscaler_soon);
	CHECK(t_looks == 0 && RowOfUpscaler(run).empty() && run.choices.Now().upscaler == UpscalerKind::Fsr3);

	FakeBoard::g_server.holds = took - 40; // (the game takes 40 MiB at the moment at which it goes: it has not come to take less by that)
	MemoryIs({.available = took + 20}); // and once more: this time it gives way itself
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && Soon([&] { return log.Any("upscaler_gives_way"); }));
	CHECK(run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 1440) == took);
	Leaves(run);
	const int looks = g_looks;
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	CHECK(g_looks == looks && session.Now().phase == Upscale::Phase::Waiting); // nobody looks for one that is not chosen
	MemoryIs(kPlenty);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); })); // and a choice does not wait
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Off(); }));
}

// An upscaler that waits has nearly found room, and frame generation holds back for its start. The player takes another in these seconds, which runs at once, or goes
// back to the game's own: nothing is about to start any more, and frame generation goes on.
PICTURE_TEST(RunNothingComesSoonAfterAnotherChoice) {
	for (const auto other: {UpscalerKind::Fsr3, UpscalerKind::Game}) {
		auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}}, "PPSA01341");
		auto& session = run.upscaler.Session();
		auto& stage   = run.guides.Stage();
		Proves(run);
		run.frames.StartWorker();
		MemoryIs({.available = 200});
		run.changes.Apply({.upscaler = UpscalerKind::HlxDlss});
		run.changes.SetFrameGen(FrameGenMode::Fsr3);
		(void)stage.GuidesFor({3840, 2160});
		CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
		CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && !run.frames.StageFacts().upscaler_soon);
		CHECK(Soon([&] { return stage.Now().why == FrameGen::Why::Memory; })); // (it too has found too little: with plenty at its first look it would start at once)
		MemoryIs(kPlenty);
		CHECK(Soon([&] { return run.frames.StageFacts().upscaler_soon && stage.Now().why == FrameGen::Why::Upscaler; }) && !run.frames.StageFacts().upscaler_ahead);
		if (other == UpscalerKind::Game) {
			run.changes.Apply({.upscaler = other});
		} else {
			Starts(run);
			CHECK(Soon([&] { return session.Running(); }, 200)); // (before the watch has looked again)
		}
		CHECK(!run.frames.StageFacts().upscaler_soon && !run.frames.StageFacts().upscaler_ahead);
		CHECK(Soon([&] { return stage.Runs(); }, 12000) && session.Running() == (other != UpscalerKind::Game));
		run.changes.SetFrameGen(FrameGenMode::Off);
		Leaves(run);
		CHECK(Soon([&] { return !Upscale::IsUp(session.Now()); }));
	}
}

// The server ends for want of memory, and has given back what it had before Kyty hears of it. What there was a moment ago says why.
PICTURE_TEST(RunServerDiesForLackOfMemory) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	FakeBoard::g_server.takes = 300;
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	MemoryIs({.available = 340}); // (40 beside it: too little, and not yet for three seconds)
	const int looks = g_looks;
	CHECK(Soon([&] { return g_looks >= looks + 2; }));
	FakeBoard::g_server.dies = true;
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && Memory::AvailableMiB() == 340 && Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }));
	Leaves(run);
}

// The server is late with memory to spare. KYTY_HLX_PATIENCE=0: that is a failure of its own, and lasts.
PICTURE_TEST(RunEndsWithALateServer) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_HLX_PATIENCE", "0"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	FakeBoard::g_server.late = true;
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && Soon([&] { return session.Now().phase == Upscale::Phase::Failed; }) && !session.Now().no_room);
	CHECK(RowOfUpscaler(run) == "Game: It stopped by itself");
}

// Without that: the server lives, so once is no failure, and it goes on after a trial. The third time within a minute each it is stopped, and comes back by itself after a time,
// whether or not anybody looks for memory, and whatever memory is waited for meanwhile (a stall of 1 % is seen in games that run well).
PICTURE_TEST(RunStopsForALateServer) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                        {"KYTY_HLX_MEMORY_GUARD", "0"}, {"KYTY_HLX_PATIENCE", "1"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	const uint32_t first = session.Now().generation;
	for (const uint64_t id: {1, 2, 3}) {
		FakeBoard::g_server.late = true;
		Owes(run, id);
		run.frames.InputsPassed(id, true);
		CHECK(Opens(run, id));
		FakeBoard::g_server.late = false;
		if (id != 3) CHECK(Soon([&] { return session.Running(); }) && session.Now().generation == first && run.upscaler.TakeHistoryBegins());
	}
	MemoryIs({.available = 100, .stall = 2.0});
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && !session.Now().no_room);
	CHECK(RowOfUpscaler(run) == "Game: It gave no answer in time. It starts again by itself" && run.choices.Now().upscaler == UpscalerKind::Fsr3);
	for (const auto& f: Control::RunningFallbacks().All()) CHECK(f.row != "upscaler" || !Control::FallbackLasting(f));
	const FastTime fast;
	const double   since = MonoSec();
	CHECK(Soon([&] { return session.Off(); }, 14000)); // (10 s after the first run that did not last)
	CHECK(MonoSec() - since > 9.5);
	Leaves(run);
}

// The first late frame, and then no answer at all: the run is given up, the choice stays, and nothing is saved over it.
PICTURE_TEST(RunGivesUpASilentServer) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                        {"KYTY_HLX_PATIENCE", "1"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	FakeBoard::g_server.late = FakeBoard::g_server.holds_trial = true;
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && Soon([&] { return session.Builds(); }) && Soon([&] { return !session.Builds(); }) && !session.Running()); // (2 s)
	FakeBoard::g_server.late = FakeBoard::g_server.holds_trial = false;
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && !session.Now().no_room);
	CHECK(RowOfUpscaler(run) == "Game: It gave no answer in time. It starts again by itself" && run.choices.Now().upscaler == UpscalerKind::Fsr3);
	for (const auto& f: Control::RunningFallbacks().All()) CHECK(f.row != "upscaler" || !Control::FallbackLasting(f));
	Leaves(run);
}

// It stood still with the whole machine, for which memory was short though 244 MiB are left: the player reads that it waits, his choice stays, and it comes back.
PICTURE_TEST(RunWaitsAfterAStandstill) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                        {"KYTY_HLX_PATIENCE", "1"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	session.FrameFailed({.end = Upscale::FrameEnd::Timeout, .waited_ms = 700, .limit_ms = 500, .stood_still = {.full_stall_ms = 600}});
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && RowOfUpscaler(run) == "Game: " + kWaits);
	for (const auto& f: Control::RunningFallbacks().All()) CHECK(f.row != "upscaler" || !Control::FallbackLasting(f));
	CHECK(run.choices.Now().upscaler == UpscalerKind::Fsr3); // (its way back is that of every lack of memory: RunComesBackAfterALoad)
	Leaves(run);
}

// Without the guard nobody looks for room, so nothing waits: that memory was short is still what the player reads, for the frame worker has looked itself.
PICTURE_TEST(RunWithoutTheGuardWaitsForNothing) {
	auto& run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                        {"KYTY_HLX_MEMORY_GUARD", "0"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }));
	FakeBoard::g_server.late = true;
	MemoryIs({.available = 36});
	Owes(run, 1);
	run.frames.InputsPassed(1, true);
	CHECK(Opens(run, 1) && Soon([&] { return Upscale::StopAhead(session.Now()) || !Upscale::IsUp(session.Now()); }) && session.Now().no_room);
	CHECK(Soon([&] { return !Upscale::IsUp(session.Now()); }) && RowOfUpscaler(run) == "Game: There was not enough memory. Smaller sizes need less");
	CHECK(session.Now().phase == Upscale::Phase::Failed);
	for (const auto& f: Control::RunningFallbacks().All()) CHECK(f.row != "upscaler" || Control::FallbackLasting(f));
	const int looks = g_looks;
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	CHECK(g_looks == looks);
}

// It waits for more than there is, and the player takes a smaller render size: the wait is for what that needs, from now on.
PICTURE_TEST(RunWaitsForWhatIsChosenNow) {
	auto&      run     = NewRun({});
	auto&      session = run.upscaler.Session();
	const long large = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1440, 2160), small = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1080, 2160);
	CHECK(small + 128 < large + 64);
	run.choices.Change([](Control::Choices& c) { c.upscaler = UpscalerKind::Fsr3; });
	MemoryIs({.available = small + 128});
	FakeBoard::g_server.there = true;
	run.frames.StartWorker();
	CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	CHECK(!run.frames.StageFacts().upscaler_soon);
	run.changes.Apply({.render = {{.preset = Preset::Performance, .level = run.choices.LevelOf(Preset::Performance)}}});
	CHECK(Soon([&] { return run.frames.StageFacts().upscaler_soon; }, 1000) && Soon([&] { return session.Off(); }, 7000)); // (5 s: this has not been tried)
	Leaves(run);
}

// What the automatic start picks is the player's choice of before: without room for it the choice stays, and the start waits as one that was lost in play.
PICTURE_TEST(RunAutomaticStartWaitsForRoom) {
	auto& run = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                    {"KYTY_UPSCALER", "auto"}, {"KYTY_UPSCALER_AUTO", "fsr3"}}, "PPSA01341");
	auto& session = run.upscaler.Session();
	MemoryIs({.available = 200});
	FakeBoard::g_server.there = true;
	Proves(run); // (which tells of it)
	CHECK(Soon([&] { return run.choices.Now().upscaler == UpscalerKind::Fsr3; }) && !run.changes.Refused());
	const int started = FakeBoard::g_server.started;
	CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && session.Now().failed == Upscale::FailedAt::Start && FakeBoard::g_server.started == started);
	CHECK(RowOfUpscaler(run) == "Game: " + kWaits);
	Leaves(run);
}

namespace {
// The GPU has got through a boundary's work with the upscaler's images: the marks that the translator puts behind it.
void PassesTheImages(Run::GameRun& run, const Run::Boundary& out) {
	if (out.gate != 0 || out.reads_images) GpuMarks(run, Upscale::ImageWork::Frame, out.id);
	GpuMarks(run, Upscale::ImageWork::EarlyCopies, out.early_copies);
}
// A game's PSSR packets, one after the other, from 1080 lines in images of 1440 to 2160.
struct Packets {
	Run::GameRun& run;
	uint64_t      sent = 0;
	std::function<void(Libs::Graphics::Pssr::Request&, Libs::Graphics::Pssr::Extension&)> change = {}; // of the next ones

	Run::Boundary Take(std::shared_ptr<Run::Written>* written) {
		namespace P = Libs::Graphics::Pssr;
		P::Request   r {};
		P::Extension e {};
		const auto   image = [](uint32_t (&to)[8], uint64_t at, uint32_t w, uint32_t h, uint32_t format) {
			const auto t = Gpu::LinearTexture(at, w, h, format);
			std::memcpy(to, t.fields, sizeof(to));
		};
		image(r.output, 0x5000000000ull, 3840, 2160, 36 /* R11G11B10F */);
		image(r.input, 0x4000000000ull, 2560, 1440, Gpu::kRgba16f);
		image(r.depth, 0x4100000000ull, 2560, 1440, Gpu::kR32f);
		image(r.motion, 0x4200000000ull, 2560, 1440, Gpu::kRg16f);
		r.width           = 1920;
		r.height          = 1080;
		r.context         = 42;
		r.motion_scale[0] = r.motion_scale[1] = r.pre_exposure = 1.0f;
		r.flags = e.title_flags = P::kReverseDepth;
		e.magic              = P::ExtensionMagic;
		e.dwords             = P::ExtensionDwords;
		e.source             = static_cast<uint32_t>(P::Source::Mfsr2);
		e.present            = P::kHasColorSpace | P::kHasDepthRange;
		e.depth_range[0]     = 0.125f;
		e.depth_range[1]     = 1024.0f;
		e.context_width      = 3840;
		e.context_height     = 2160;
		e.context_generation = 1;
		e.dispatch_id        = static_cast<uint32_t>(100 + ++sent);
		if (change) change(r, e);
		uint32_t body[P::PacketBodyV2];
		std::memcpy(body, &r, sizeof(r));
		std::memcpy(body + P::RequestDwords, &e, sizeof(e));
		Run::Boundary out;
		CHECK(run.frames.TakePacket(0x9000 + sent, body, static_cast<uint32_t>(std::size(body)), {}, &out, Run::WrittenNow(written)));
		return out;
	}
	void Passes(const Run::Boundary& out) { // the GPU, and the game's next flip
		if (out.id != 0) run.frames.InputsPassed(out.id, true);
		PassesTheImages(run, out);
		if (out.retire_id != 0) run.frames.OutputPassed(out.retire_id, true);
		run.guides.Stage().FlipPassed();
	}
	void Send() {
		std::shared_ptr<Run::Written> written;
		const auto                    out = Take(&written);
		if (out.call) out.call->answer.kind = Gpu::CallAnswer::Kind::Taken; // (the translator's)
		Passes(out);
	}
	template <class Done>
	bool Until(Done done, int ms = 12000) { // a packet every 5 ms
		const auto ends = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(MonoSpan(ms / 1e3));
		while (!done() && std::chrono::steady_clock::now() < ends) {
			Send();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return done();
	}
	[[nodiscard]] std::string Reason() const {
		const char* why = run.frames.Packets().Now().plain_reason;
		return why != nullptr ? why : "";
	}
};
// With images for 4K, so that there is an amount of memory that is too little for the upscaler and enough for frame generation.
Env For4K(Env env) {
	env.emplace_back("KYTY_UPSCALER_FIT", "0");
	return env;
}
Env WithPackets(const char* upscaler, const char* guard = "1") {
	return {{"KYTY_NATIVE_PSSR", "hlx-hdr"}, {"KYTY_UPSCALER", upscaler}, {"KYTY_HLX_MEMORY_GUARD", guard}, {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_RENDER_PRESET_PATCH", ""}};
}
} // namespace

// The game's packets stop, and its pictures go on: they are its own from then on, whether anybody knows its TAA or not. A TAA that is a draw is known by the
// dispatch that reads its picture. The next packet ends it.
PICTURE_TEST(RunSaysNoSizeOfAPictureLongGone) {
	Run::LastLines lines;
	CHECK(lines.At(0) == 0 && lines.At(5) == 0);
	lines.Seen(864, 100);
	CHECK(lines.At(100) == 864 && lines.At(100.9) == 864 && lines.At(101.1) == 0);
	lines.Seen(900, 200);
	CHECK(lines.At(200.5) == 900);
}

PICTURE_TEST(RunSaysWhoseThePictureIsWithoutPackets) {
	static std::atomic<double> later;
	later = 0;
	MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + later; });
	const uint64_t reader = PictureTests::FakeShader(1, 0xd337c34aa8db8ce1ull); // (the profile's, whose TAA is a draw)
	g_pssr                = true;
	Env env               = WithPackets("fsr3");
	env.emplace_back("KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA21564-01.019.000-869427fee21b.json");
	auto&             run     = NewRun(env, "PPSA21564", false);
	Packets           game {.run = run};
	const std::string nothing = "Game: " + Control::WhyText({Control::Because::NoScene}), own = "Game: " + Control::WhyText({Control::Because::PssrNotUsed});
	const auto        plays   = [&](int half_seconds, bool scene) {
		for (int i = 0; i < half_seconds; i++) {
			later = later + 0.5;
			if (scene) run.frames.PacketDispatch(reader, 0);
			for (int flip = 0; flip < 30; flip++) run.frames.FlipPassed();
		}
	};
	const auto differs = [&] { const auto row = RowOfUpscaler(run); return row != nothing && row != own; };
	CHECK(run.title.Profile().TaaIsDraw());
	FakeBoard::g_server.there = true;
	MemoryIs(kPlenty);
	run.frames.Prepare();
	run.frames.StartWorker();
	CHECK(game.Until([&] { return run.upscaler.Session().Running() && RowOfUpscaler(run).empty(); }, 14000));
	const auto lines = [&] { return run.frames.PacketLines().Largest(); }; // what the overlay, the status line and the menu say the game renders at
	CHECK(lines() == 1080 && run.frames.PacketLines().Last() == 1080);
	plays(8, false);
	CHECK(differs() && lines() == 1080); // (a moment)
	plays(4, false);
	CHECK(RowOfUpscaler(run) == nothing && lines() == 0);
	game.Send();
	CHECK(RowOfUpscaler(run).empty() && lines() == 1080);
	for (int i = 0; i < 8; i++) { // (a pass that looks like its TAA while packets come is nothing to anybody, and is not looked at)
		game.Send(), run.frames.FlipPassed();
		later = later + 0.9;
		run.frames.PacketDispatch(reader, 0);
	}
	CHECK(run.frames.OwnTaaSeconds() == 0);
	run.frames.FlipPassed();
	CHECK(lines() == 1080);
	plays(2, true); // (its own TAA is seen: that is no moment without a scene, and nothing to wait for)
	CHECK(lines() == 0 && differs());
	game.Send();
	CHECK(lines() == 1080);
	run.frames.FlipPassed();
	g_in_headset = true; // (the same: its pictures are made for a headset now)
	CHECK(lines() == 1080);
	run.frames.FlipPassed();
	CHECK(lines() == 0);
	g_in_headset = false;
	plays(12, true);
	CHECK(run.frames.OwnTaaSeconds() > 5 && RowOfUpscaler(run) == own);
	g_refused_seconds = 6; // (Kyty's library has refused it, and that is why)
	CHECK(RowOfUpscaler(run) == "Game: Kyty refused the game its PSSR: its pictures do not fit");
	g_refused_seconds = 0;
	plays(12, true); // (it goes on: the row was waited for in real time)
	CHECK(RowOfUpscaler(run) == own);
	game.Send();
	CHECK(RowOfUpscaler(run).empty());
	later = later + 100; // the game stands still: nothing is known of its next picture, and the last is still there
	CHECK(differs() && lines() == 1080);
	game.Send();
	g_held = true; // (Kyty's menu, over the scene: the game shows its last picture on and on)
	plays(60, false);
	CHECK(RowOfUpscaler(run).empty() && lines() == 1080);
	g_held = false;
	plays(12, true);
	CHECK(run.frames.OwnTaaSeconds() > 5); // (not the row, which is waited for in real time)
	g_held = true; // (over the picture of its own TAA, which stands still with it)
	plays(60, false);
	CHECK(RowOfUpscaler(run) == own && lines() == 0);
	g_held = false;
	run.upscaler.AskStop(); // (the next case's start would wait for this server's end: Fsr31::Host::Join)
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	g_pssr = false;
	MonoSetSource(nullptr);
}

// A game's packets, and too little memory for the upscaler that the player picks: it waits, as on every other way, and frame generation, which has given way for its
// start, comes back beside it. So it does when both have waited from the start, and when the room is gone again before a packet could use it. With room for both the
// upscaler starts by itself, then frame generation. The translator reads no file for any of it.
// (These cases wait seconds for what they wait for, in a time that goes faster. So each kind is one of its own: a build host runs the parts of this program side by side.)
template <bool picked>
static void PacketsWait() {
	using Upscale::Phase;
	const FastTime fast;
	g_pssr = true;
	auto&      run     = NewRun(For4K(WithPackets(picked ? "game" : "fsr3")), "PPSA38500", false);
	auto&      session = run.upscaler.Session();
	auto&      stage   = run.guides.Stage();
	Packets    game {.run = run};
	const long needs = run.upscaler.NeedMiB(UpscalerKind::Fsr3, 1080, 2160), all = needs - 10;
	const auto apart = [&] { return session.Now().phase == Phase::Waiting && stage.Runs(); };
	FakeBoard::g_server.there = true;
	g_shares                  = &run;
	MemoryIs({.available = (picked ? all : 100) + Memory::kKeepMiB});
	run.frames.Prepare();
	run.frames.StartWorker();
	t_looks = 0;
	game.Send();
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	(void)stage.GuidesFor({3840, 2160});
	CHECK(stage.CostMiB(run.guides.Chosen()) + 128 <= all); // (memory/returnRule.h)
	if (picked) {
		CHECK(game.Until([&] { return stage.Runs(); }) && game.Reason() == "own");
		run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	}
	CHECK(game.Until([&] { return session.Now().phase == Phase::Waiting; }) && !run.frames.StageFacts().upscaler_ahead);
	CHECK(game.Until([&] { return stage.Now().why == FrameGen::Why::Memory || apart(); }));
	MemoryIs({.available = all + Memory::kKeepMiB});
	CHECK(game.Until(apart) && run.choices.Now().upscaler == UpscalerKind::Fsr3);
	game.Send();
	CHECK(game.Reason() == "memory");
	CHECK(RowOfUpscaler(run) == std::string(Control::kPlainScaling) + ": " + kWaits);

	if (picked) { // there is room, and the game takes it before its next packet
		MemoryIs(kPlenty);
		const double since = MonoSec();
		CHECK(Soon([&] { return session.Off(); }, 14000) && run.frames.StageFacts().upscaler_ahead);
		CHECK(MonoSec() - since > 9.5); // (10 s, for it has not run yet: memory/returnRule.h)
		MemoryIs({.available = all + Memory::kKeepMiB});
		CHECK(game.Until([&] { return session.Now().phase == Phase::Waiting; }) && game.Until(apart));
	} else {
		MemoryIs(kPlenty);
		const double since = MonoSec();
		CHECK(game.Until([&] { return session.Running(); }, 14000));
		const double runs = MonoSec();
		CHECK(runs - since > 9.5);
		CHECK(game.Until([&] { return stage.Runs(); }));
		CHECK(MonoSec() - runs > 4.5); // (memory/returnRule.h: 5 s)
		CHECK(run.frames.Packets().Upscaled() > 0 && RowOfUpscaler(run).empty());
	}
	CHECK(t_looks == 0);
	run.changes.SetFrameGen(FrameGenMode::Off);
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(Soon([&] { return !Upscale::IsUp(session.Now()); }));
	g_pssr = false;
}
PICTURE_TEST(RunPacketsWaitAsEveryFrame) { PacketsWait<true>(); }
PICTURE_TEST(RunPacketsWaitFromTheStart) { PacketsWait<false>(); }

// Frame generation runs, and the player picks an upscaler for which there would be too little even with all that it holds. It goes on meanwhile: once stopped it would
// have to find more than it ran in. With a packet of the game's as with a frame of its TAA. Where that is enough it gives way, and the upscaler starts.
template <bool packets>
static void DoesNotGiveWay() {
	using Upscale::Phase;
	g_pssr             = packets;
	auto&      run     = packets ? NewRun(For4K(WithPackets("game")), "PPSA38500", false)
	                             : NewRun(For4K({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}}), "PPSA01341");
	auto&      session = run.upscaler.Session();
	auto&      stage   = run.guides.Stage();
	Packets    game {.run = run};
	const auto frame = [&] {
		if (packets) return game.Send();
		stage.FlipPassed();
		if (run.choices.Upscales()) (void)run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()});
	};
	const auto until = [&](const std::function<bool()>& done) {
		for (int i = 0; i < 2400 && !done(); i++) {
			frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return done();
	};
	if (packets) {
		run.frames.Prepare();
	} else {
		Proves(run);
	}
	run.frames.StartWorker();
	FakeBoard::g_server.there = true;
	g_shares                  = &run;
	const long needs = run.upscaler.NeedMiB(UpscalerKind::Fsr3, packets ? 1080 : 1440, 2160);
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	(void)stage.GuidesFor({3840, 2160});
	const long frames = stage.CostMiB(run.guides.Chosen()), all = frames + 77;
	CHECK(all < needs && all < frames + 128);
	MemoryIs({.available = all + Memory::kKeepMiB});
	CHECK(until([&] { return stage.Runs(); }));
	const uint32_t grant = stage.Allowed(run.guides.Chosen()).number;

	run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (no frame asks for the start yet, and its stage has looked)
	CHECK(run.frames.StageFacts().upscaler_ahead && stage.Runs());
	CHECK(until([&] { return session.Now().phase == Phase::Waiting; }) && run.choices.Now().upscaler == UpscalerKind::Fsr3);
	const auto began = std::chrono::steady_clock::now();
	CHECK(until([&] { return std::chrono::steady_clock::now() - began > std::chrono::milliseconds(700); })); // (its stage has looked again)
	CHECK(stage.Runs() && stage.Allowed(run.guides.Chosen()).number == grant && session.Now().phase == Phase::Waiting);

	MemoryIs({.available = needs + Memory::kKeepMiB + 64}); // with what it holds there is just enough
	CHECK(until([&] { return session.Running(); }) && !stage.Runs());
	run.changes.SetFrameGen(FrameGenMode::Off);
	Leaves(run);
	CHECK(until([&] { return !Upscale::IsUp(session.Now()); }));
	g_pssr = false;
}
PICTURE_TEST(RunFrameGenDoesNotGiveWayForNothing) { DoesNotGiveWay<false>(); }
PICTURE_TEST(RunFrameGenDoesNotGiveWayToPackets) { DoesNotGiveWay<true>(); }

// ---- An upscaler that works in the game's own frame (upscale/inFrame.h) ----
namespace {
// Made up: its commands are a few numbers, others for a first picture, a second and the later ones, and what it is asked and told is written down.
struct MadeUpInFrame final: Upscale::InFrame {
	using Answer = Upscale::Recorded::Answer;

	std::string Start(const Ask& ask, const std::function<std::string(uint64_t)>& room) override {
		starts++;
		asked = ask;
		if (at_start) std::exchange(at_start, nullptr)();
		if (!refuses.empty()) return refuses;
		if (std::string why = room(171ull << 20u); !why.empty()) return why;
		std::lock_guard lock(mutex);
		runs = true, pictures = 0;
		reach = {.writes = {{0x7000000000, 0x1000}}, .library = {{0x7100000000, 0x1000}}};
		leaves = {.size = ask.makes == Size {} ? ask.output : ask.makes};
		if (leaves.size != ask.output && !ask.resizes_itself) leaves.in_image = true, leaves.image = Gpu::TiledTexture(0x7200000000, leaves.size, ask.format);
		return {};
	}
	Upscale::Recorded Record(const Upscale::InFramePicture& picture, uint64_t frame, bool reset) override {
		if (meanwhile) std::exchange(meanwhile, nullptr)();
		std::lock_guard lock(mutex);
		records++;
		last = picture;
		if (!runs) return {.answer = Answer::NotRunning, .error = "it does not run"};
		if (says != Answer::Ready) return {.answer = says, .error = "a made-up reason"};
		const auto [there, is_new] = owed.try_emplace(frame, Commands {});
		if (is_new) {
			const uint32_t first = reset ? 1u : pictures == 1 ? 2u : 3u;
			there->second        = {{first, first, static_cast<uint32_t>(frame)}, reset};
			pictures             = reset ? 1 : pictures + 1;
		}
		return {.answer = Answer::Ready, .address = reinterpret_cast<uint64_t>(there->second.words.data()), .dwords = 3, .reset = there->second.reset, .error = {}};
	}
	void Passed(uint64_t frame, bool ran) override {
		std::lock_guard lock(mutex);
		if (owed.erase(frame) != 0) (ran ? ran_ : never).push_back(frame);
	}
	void EndsWithTheGpuIdle() override { idle_ends++; }
	bool Stop() override {
		std::lock_guard lock(mutex);
		runs = false;
		if (!owed.empty()) return false;
		stops++;
		return true;
	}
	const Upscale::Reach& MayTouch() const override { return reach; }
	const Upscale::Makes& Leaves() const override { return leaves; }
	size_t                Owed() {
        std::lock_guard lock(mutex);
        return owed.size();
	}

	struct Commands {
		std::array<uint32_t, 3> words {};
		bool                    reset = false;
	};
	std::mutex                   mutex;
	std::map<uint64_t, Commands> owed;
	std::vector<uint64_t>        ran_, never;
	Upscale::Reach               reach;
	Upscale::Makes               leaves;
	Upscale::InFramePicture      last;
	Ask                          asked;
	std::string                  refuses;
	Answer                       says = Answer::Ready;
	std::function<void()>        at_start, meanwhile; // once, as it is asked
	std::atomic<int>             starts {0}, stops {0}, idle_ends {0};
	int                          records = 0, pictures = 0;
	bool                         runs    = false;
};
// A game with it, whose packets the test looks at one by one.
struct InFrameGame {
	MadeUpInFrame& upscaler = *new MadeUpInFrame; // (as the emulator's, never freed)
	Run::GameRun&  run;
	Packets        game {.run = run};

	explicit InFrameGame(const Env& more = {}): run(New(&upscaler, more)) {
		run.frames.Prepare();
		run.frames.StartWorker();
	}
	~InFrameGame() { // it has gone, so that nobody looks at the memory for it in the next test
		run.changes.SetFrameGen(FrameGenMode::Off);
		run.changes.Apply({.upscaler = UpscalerKind::Game});
		{
			std::lock_guard lock(upscaler.mutex);
			upscaler.owed.clear();
		}
		CHECK(Soon([&] { return !Upscale::IsUp(Session().Now()) && Session().Now().phase != Upscale::Phase::Starting; }));
		g_pssr = false;
	}
	static Run::GameRun& New(MadeUpInFrame* upscaler, const Env& more) {
		static auto& kept = *new std::vector<MadeUpInFrame*>;
		kept.push_back(upscaler);
		g_in_frame = upscaler;
		g_pssr     = true;
		Env env    = WithPackets("qssr");
		env.emplace_back("KYTY_QSSR", "1");
		env.emplace_back("KYTY_QSSR_PICK", "0"); // (Game stops it then; what Kyty picks: RunPicks...)
		env.insert(env.end(), more.begin(), more.end());
		return NewRun(env, "PPSA38500", false);
	}
	Upscale::Session& Session() { return run.upscaler.Session(); }
	bool              Runs() {
        return game.Until([&] { return Session().Running(); }) && Soon([&] { return upscaler.Owed() == 0; });
	}
	// One packet to the translator, which lets the call in, or not.
	Run::Boundary Take(const char* refused = nullptr, std::shared_ptr<Run::Written>* written = nullptr) {
		std::shared_ptr<Run::Written> its;
		auto                          out = game.Take(written != nullptr ? written : &its);
		Answers(out, refused);
		return out;
	}
	static void Answers(const Run::Boundary& out, const char* refused = nullptr) {
		using Kind = Gpu::CallAnswer::Kind;
		if (out.call) out.call->answer = {.kind = refused != nullptr ? Kind::Refused : Kind::Taken, .reason = refused != nullptr ? refused : ""};
	}
	static uint32_t First(const Run::Boundary& out) { return *reinterpret_cast<const uint32_t*>(out.call->va); }
	std::string     Reason() const { return game.Reason(); }
};
} // namespace

// Its packets go to the game's commands as a call, without a gate, and the plain scaling stands by. The commands of a first picture, a second and a third are its
// own. The frames' lock is free while it writes them.
PICTURE_TEST(RunInFrameTakesThePackets) {
	InFrameGame g;
	const auto  first = g.Take(); // (nothing runs yet: plain scaling, and its start)
	CHECK(first.call == nullptr && first.gate == 0 && !first.before.empty() && first.retire_id != 0 && g.Reason() == "starting");
	g.game.Passes(first);
	CHECK(Soon([&] { return g.Session().Running(); }) && g.upscaler.starts == 1);
	CHECK(g.upscaler.asked.output == Size(3840, 2160) && g.upscaler.asked.color_space == 0 && g.upscaler.asked.although.empty());
	CHECK(g.run.upscaler.HoldsMiB() == 171);
	uint64_t before = first.retire_id;
	for (const uint32_t words: {1u, 2u, 3u, 3u}) {
		bool other = false;
		g.upscaler.meanwhile = [&] { // MARK, while RECORD waits for the commands
			std::thread mark([&] { g.run.frames.OutputPassed(12345, true), other = true; });
			mark.join();
		};
		const auto out = g.Take();
		CHECK(other && out.call != nullptr && out.gate == 0 && out.id == 0 && out.before.empty() && out.after.empty() && out.retire_id == before + 1);
		CHECK(InFrameGame::First(out) == words && out.call->dwords == 3);
		CHECK(out.call->instead.size() == first.before.size()); // (the same commands, with another table)
		CHECK(out.call->writes.size() == 1 && out.call->writes[0].va == 0x7000000000 && out.call->library[0].va == 0x7100000000);
		CHECK(g.upscaler.last.render == Size(1920, 1080) && g.upscaler.last.reversed_depth);
		CHECK(g.upscaler.Owed() == 1);
		g.game.Passes(out);
		CHECK(g.upscaler.Owed() == 0);
		before = out.retire_id;
	}
	CHECK(g.run.frames.Packets().Upscaled() == 4 && RowOfUpscaler(g.run).empty() && g.run.upscaler.MadeLines() == 2160);

	// The player goes back: it stops once the GPU is through its pictures, and not before.
	const auto last = g.Take();
	g.run.changes.Apply({.upscaler = UpscalerKind::Game});
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(g.upscaler.stops == 0 && g.Session().Now().phase == Upscale::Phase::Draining);
	CHECK(g.Take().call == nullptr && g.Reason() == "own");
	g.game.Passes(last);
	CHECK(Soon([&] { return g.Session().Off(); }) && g.upscaler.stops == 1 && g.run.upscaler.MadeLines() == 0);
}

// "Upscale to" below the output: it is asked for that size, and what it leaves in an image of Kyty's is stretched behind the call. One that writes the game's output
// itself needs nothing behind it. A new choice in play starts it again.
PICTURE_TEST(RunInFrameMakesASmallerPicture) {
	for (const bool itself: {false, true}) {
		InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1440"}, {"KYTY_QSSR_RESIZE", itself ? "own" : "kyty"}});
		CHECK(g.Runs());
		const auto& asked = g.upscaler.asked;
		CHECK(asked.output == Size(3840, 2160) && asked.makes == Size(2560, 1440) && asked.format == 36 && asked.resizes_itself == itself);
		const auto out = g.Take();
		CHECK(out.call != nullptr && out.after.empty() && !out.call->instead.empty() && out.call->behind.empty() == itself);
		CHECK(g.run.upscaler.MadeLines() == (itself ? 2160 : 1440)); // (the overlay's: what is written, not what its network makes)
		CHECK(std::ranges::equal(g.upscaler.last.output, Gpu::LinearTexture(0x5000000000ull, 3840, 2160, 36).fields)); // (the game's, in both)
		if (!itself) {
			// The same program as plain scaling, with a table of its own in the frame's slot.
			CHECK(out.call->behind.size() == out.call->instead.size() && out.call->behind != out.call->instead);
			const auto  at    = [&](const std::vector<uint32_t>& words) { // the table's address: the first two of the user data
                const auto set = std::ranges::find(words, 0x240u);
                return set[1] | (static_cast<uint64_t>(set[2]) << 32u);
			};
			const auto& page  = g.run.page.Page();
			const auto  first = page.TableVa({Gpu::SetId::Slot, static_cast<uint32_t>(out.retire_id % Gpu::kSlots) * Gpu::kTablesPerSlot});
			CHECK(at(out.call->instead) >= first && at(out.call->behind) == at(out.call->instead) + page.TableVa({Gpu::SetId::Slot, 2}) - page.TableVa({Gpu::SetId::Slot, 0}));
		}
		g.game.Passes(out);

		const int starts = g.upscaler.starts;
		g.run.changes.Apply({.upscaler = UpscalerKind::Qssr, .output_h = 2160});
		CHECK(g.game.Until([&] { return g.upscaler.starts > starts && g.Session().Running(); }) && g.upscaler.asked.makes == Size {});
		const auto whole = g.Take();
		CHECK(whole.call != nullptr && whole.call->behind.empty() && g.run.upscaler.MadeLines() == 2160);
		g.game.Passes(whole);
	}
	InFrameGame unset({{"KYTY_UPSCALE_OUTPUT", "1080"}});
	CHECK(unset.Runs() && unset.upscaler.asked.makes == Size(1920, 1080) && unset.upscaler.asked.resizes_itself);
	// The game renders more lines than that from now on: it starts again and makes all of the output, and no picture is refused.
	unset.game.change = [](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) { r.width = 2560, r.height = 1440; };
	const int records = unset.upscaler.records;
	unset.game.Send();
	CHECK(unset.Reason() == "layout" && unset.upscaler.records == records);
	CHECK(unset.game.Until([&] { return unset.upscaler.starts == 2 && unset.Session().Running(); }) && unset.upscaler.asked.makes == Size {});
}

// A game whose later passes take PSSR's output for exposed: whoever writes that, the exposure of the packet is applied behind him, once. An upscaler in the game's frame,
// with and without a picture that Kyty stretches, the plain scaling that stands by for it, plain scaling, and an upscaler with images of its own.
namespace {
int TimesExposed(const std::vector<uint32_t>& words) { // how often; 0, too, if anything is written behind it
	const auto of = [](Gpu::ProgramId id) { return static_cast<uint32_t>((PictureTests::FakeKfd::The().va + Gpu::Get(id).at) >> 8u); };
	std::vector<uint32_t> programs;
	for (size_t i = 0; i + 1 < words.size(); i++) {
		if (words[i] == 0x20Cu) programs.push_back(words[i + 1]); // (COMPUTE_PGM_LO)
	}
	return programs.empty() || programs.back() != of(Gpu::ProgramId::TimesExposure) ? 0 : static_cast<int>(std::ranges::count(programs, of(Gpu::ProgramId::TimesExposure)));
}
void GivesExposure(Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) {
	const auto t = Gpu::LinearTexture(0x4300000000ull, 1, 1, Gpu::kR32f);
	std::memcpy(r.exposure, t.fields, sizeof(r.exposure));
}
} // namespace
PICTURE_TEST(RunPacketsGetTheirExposure) {
	for (const bool exposed: {false, true}) {
		const int times = exposed ? 1 : 0;
		g_exposed       = exposed;
		for (const char* resize: {"", "own", "kyty"}) {
			Env env;
			if (*resize != 0) env = {{"KYTY_UPSCALE_OUTPUT", "1440"}, {"KYTY_QSSR_RESIZE", resize}};
			InFrameGame g(env);
			g.game.change    = GivesExposure;
			const auto first = g.Take(); // (nothing runs yet)
			CHECK(first.call == nullptr && TimesExposed(first.before) == times);
			g.game.Passes(first);
			CHECK(g.Runs());
			const auto out = g.Take();
			CHECK(out.call != nullptr && TimesExposed(out.call->instead) == times && TimesExposed(out.call->behind) == times && out.before.empty());
			g.game.Passes(out);
			if (!exposed || *resize != 0) continue;
			g.game.change   = {}; // no exposure: no upscaler, and plain scaling as well as it can
			const auto none = g.Take();
			CHECK(none.call == nullptr && TimesExposed(none.before) == 0 && !none.before.empty() && g.Reason() == "contract");
			g.game.Passes(none);
		}
		g_pssr     = true;
		auto&   run = NewRun(WithPackets("fsr3", "0"), "PPSA38500", false);
		Packets game {.run = run, .change = GivesExposure};
		FakeBoard::g_server.there = true;
		run.frames.Prepare();
		run.frames.StartWorker();
		CHECK(game.Until([&] { return run.upscaler.Session().Running() && run.frames.Packets().Upscaled() > 0; }));
		std::shared_ptr<Run::Written> written;
		const auto                    out = game.Take(&written);
		CHECK(out.gate != 0 && TimesExposed(out.after) == times);
		game.Passes(out);
		run.changes.Apply({.upscaler = UpscalerKind::Game});
		CHECK(Soon([&] { return !Upscale::IsUp(run.upscaler.Session().Now()); }));
		g_pssr = false;
	}
	g_exposed = false;
}

// What it is told of the exposure is what the game gives its own PSSR, the image and the number; for a trial neither image nor a word of the game's.
PICTURE_TEST(RunInFrameExposure) {
	for (const bool meters: {false, true}) {
		InFrameGame g(meters ? Env {{"KYTY_QSSR_AUTO_EXPOSURE", "1"}} : Env {});
		CHECK(g.Runs());
		std::array<uint32_t, 8> given {};
		g.game.change = [&](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) {
			const auto t = Gpu::LinearTexture(0x5100000000ull, 1, 1, 77);
			std::memcpy(r.exposure, t.fields, sizeof(r.exposure));
			std::copy(std::begin(r.exposure), std::end(r.exposure), given.begin());
			r.pre_exposure = 10;
		};
		CHECK(g.Take().call != nullptr && g.upscaler.last.pre_exposure == 10 && g.upscaler.last.auto_exposure == meters);
		CHECK(std::ranges::equal(g.upscaler.last.exposure, meters ? std::array<uint32_t, 8> {} : given));
	}
}

// The same where the game says beforehand how large its render size can get.
PICTURE_TEST(RunInFrameMakesNoLessThanTheGameRenders) {
	for (const auto [largest, makes]: {std::pair {1296u, Size {}}, std::pair {1080u, Size {1920, 1080}}}) {
		g_largest = Size {largest * 16 / 9, largest};
		InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1080"}});
		g.game.change = [](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) { r.width = 1600, r.height = 900; };
		CHECK(g.Runs() && g.upscaler.starts == 1 && g.upscaler.asked.makes == makes);
	}
	// It renders more than it said: that is no measure then, and it is ready for any size at once.
	g_largest = Size {1280, 720};
	InFrameGame more({{"KYTY_UPSCALE_OUTPUT", "1440"}});
	more.game.change = [](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) { r.width = 1600, r.height = 900; };
	CHECK(more.Runs() && more.upscaler.asked.makes == Size {});
	g_largest = Size {};
}

// A game that sets its render size itself: another size with each picture goes on with the history. A smaller output for a while (2560x1440, with the context for 4K as
// it was) is another picture to make: it starts again for that, plain scaling stands by meanwhile, and none of it counts as refused. The way back is the same.
PICTURE_TEST(RunInFrameFollowsTheGamesSizes) {
	g_largest = Size {3200, 1800};
	InFrameGame g;
	const auto  lines = [&](uint32_t h, uint32_t output) {
        g.game.change = [h, output](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension& e) {
            r.width = h * 16 / 9, r.height = h;
            if (output == 2160) return;
            const auto t = Gpu::LinearTexture(0x5000000000ull, output * 16 / 9, output, 36);
            std::memcpy(r.output, t.fields, sizeof(r.output));
            e.output_width = output * 16 / 9, e.output_height = output;
        };
	};
	lines(1080, 2160);
	CHECK(g.Runs());
	g.game.Send(), g.game.Send(), g.game.Send();
	for (const uint32_t h: {1008u, 936u, 1080u, 1440u}) {
		lines(h, 2160);
		const auto out = g.Take();
		CHECK(out.call != nullptr && InFrameGame::First(out) == 3 && g.upscaler.last.render.h == h); // (3: neither the first nor the second of a history)
		g.game.Passes(out);
	}
	CHECK(g.upscaler.starts == 1);
	int starts = 1;
	for (const uint32_t output: {1440u, 2160u, 1440u, 2160u}) {
		lines(936, output);
		const auto first = g.Take();
		CHECK(first.call == nullptr && !first.before.empty() && g.Reason() == "layout");
		g.game.Passes(first);
		CHECK(g.game.Until([&] { return g.upscaler.starts > starts && g.Session().Running(); }) && g.upscaler.starts == ++starts);
		CHECK(g.upscaler.asked.output == Size(output * 16 / 9, output) && g.upscaler.asked.makes == Size {});
		g.game.Send(), g.game.Send(), g.game.Send(); // (more than eight in a row by the end, were they counted)
		const auto out = g.Take();
		CHECK(out.call != nullptr && RowOfUpscaler(g.run).empty());
		g.game.Passes(out);
	}
	g_largest = Size {};
}

// Another render size alone: its context is for the output, and the next packet brings the size. A new history, and no start. Another output is another context.
PICTURE_TEST(RunInFrameTakesAnyRenderSize) {
	InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1440"}});
	CHECK(g.Runs() && g.upscaler.starts == 1);
	const long need = g.run.upscaler.NeedMiB(UpscalerKind::Qssr, 1080, 1440);
	for (const int level: {15, 20}) {
		(void)g.run.upscaler.TakeHistoryBegins();
		g.run.changes.Apply({.render = {{.preset = Preset::Custom, .level = level}}});
		CHECK(g.run.choices.Now().level == level && g.Session().Running());
		const auto out = g.Take();
		CHECK(out.call != nullptr && InFrameGame::First(out) == 1);
		g.game.Passes(out);
	}
	CHECK(g.upscaler.starts == 1 && g.upscaler.stops == 0);
	CHECK(need == 171 && g.run.upscaler.NeedMiB(UpscalerKind::Qssr, 720, 1440) == need); // (its own word holds for any of them)
	g.run.changes.Apply({.output_h = 2160});
	CHECK(g.game.Until([&] { return g.upscaler.starts == 2 && g.Session().Running(); }));
}

// "Upscale to" below the game's render size: no upscaler makes a picture smaller, so it makes the whole output, and refuses none. So it does once a render size that
// moves has been above it, without another start for each turn; a size that the player chooses is tried anew.
namespace {
std::string RowOfOutput(Run::GameRun& run) { // as the player reads it, beside his choice and in its details; empty: it runs as asked
	std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (a tick does something every half second)
	run.notices.Tick();
	for (const auto& f: Control::RunningFallbacks().All()) {
		if (f.row == "output") return f.asked + ", " + Control::RowStateOf(f).word + ": " + Control::RowStateOf(f).below + (Control::ComesBack(f) ? "" : " (a dialog)");
	}
	return {};
}
constexpr const char* kKept = "1080p, makes 4K: Render size larger";
std::atomic<double>   g_later {0};
struct Later { // the time can be moved on
	Later() {
		g_later = 0;
		MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + g_later; });
	}
	~Later() { MonoSetSource(nullptr); }
};
} // namespace
PICTURE_TEST(RunInFrameKeepsTheOutputForTheRenderSize) {
	const auto large = [](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) { r.width = 2560, r.height = 1440; }; // (else 1920x1080)
	{
		InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1080"}});
		g.game.change = large;
		CHECK(g.Runs() && g.upscaler.starts == 1 && g.upscaler.asked.makes == Size {});
		const auto out = g.Take();
		CHECK(out.call != nullptr && g.upscaler.last.render == Size(2560, 1440));
		g.game.Passes(out);
		CHECK(RowOfOutput(g.run) == kKept && g.run.choices.LinesWith(g.run.choices.Now()) == 2160);
	}
	InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1080"}});
	CHECK(g.Runs() && g.upscaler.asked.makes == Size(1920, 1080));
	CHECK(RowOfOutput(g.run).empty() && g.run.choices.LinesWith(g.run.choices.Now()) == 1080);
	for (int turn = 0; turn < 3; turn++) {
		g.game.change = large;
		CHECK(g.game.Until([&] { return g.upscaler.starts == 2 && g.Session().Running() && g.upscaler.last.render.h == 1440; }));
		g.game.change = nullptr;
		CHECK(g.game.Until([&] { return g.upscaler.last.render.h == 1080; }));
	}
	CHECK(g.upscaler.asked.makes == Size {} && g.run.upscaler.MadeLines() == 2160);
	// The rows and what they count say so, of this size and of any smaller one; a larger one is not kept.
	const auto now = g.run.choices.Now();
	auto       at  = [&](int level, int output_h) { return g.run.choices.LinesWith({.upscaler = now.upscaler, .level = level, .output_h = output_h}); };
	CHECK(RowOfOutput(g.run) == kKept && at(now.level, 1080) == 2160 && at(now.level, 1440) == 1440);
	CHECK(at(Titles::LevelOfSize({2560, 1440}), 1080) == 2160 && at(Titles::LevelOfSize({1920, 1080}), 1080) == 1080); // (a render size that is fixed says so before a packet does)
	auto&      room    = *new Run::MenuRoom(g.run.title, g.run.choices, g.run.guides, g.run.upscaler, {.every = 0.02, .asked = 0.3, .old = 1}); // (never freed: its thread)
	const auto counted = room.Now();
	CHECK(counted.kept_output == 1080 && counted.now.output_h == 2160 && counted.staged.output_h == 2160);
	g.run.changes.Apply({.render = {{.preset = Preset::Custom, .level = 15}}});
	CHECK(g.game.Until([&] { return g.upscaler.starts == 3 && g.Session().Running(); }) && g.upscaler.asked.makes == Size(1920, 1080));
	CHECK(RowOfOutput(g.run).empty());
}

// That ends a minute after the last picture that was larger, and not before; one larger picture begins the minute anew.
PICTURE_TEST(RunInFrameFreesTheOutputAfterAMinute) {
	const Later later;
	InFrameGame g({{"KYTY_UPSCALE_OUTPUT", "1080"}});
	const auto  large = [](Libs::Graphics::Pssr::Request& r, Libs::Graphics::Pssr::Extension&) { r.width = 2560, r.height = 1440; };
	const auto  send  = [&](bool is_large) {
		g.game.change = is_large ? std::function(large) : nullptr;
		for (int i = 0; i < 5; i++) g.game.Send();
	};
	CHECK(g.Runs());
	g.game.change = large;
	CHECK(g.game.Until([&] { return g.upscaler.starts == 2 && g.Session().Running() && g.upscaler.last.render.h == 1440; }));
	send(false);
	g_later = g_later + 55;
	send(false);
	send(true);
	send(false);
	g_later = g_later + 55;
	send(false);
	CHECK(g.upscaler.starts == 2 && g.Session().Running() && g.run.choices.LinesWith(g.run.choices.Now()) == 2160);
	g_later = g_later + 6;
	CHECK(g.game.Until([&] { return g.upscaler.starts == 3 && g.Session().Running(); }) && g.upscaler.asked.makes == Size(1920, 1080));
	CHECK(RowOfOutput(g.run).empty() && g.run.choices.LinesWith(g.run.choices.Now()) == 1080);
}

// The same of an upscaler with images of its own, in a game that moves its render size: the images are for the largest it goes to.
PICTURE_TEST(RunPacketsKeepAndFreeTheOutput) {
	const Later later;
	g_pssr    = true;
	g_largest = Size {2560, 1440};
	Env env   = WithPackets("fsr3");
	env.emplace_back("KYTY_UPSCALE_OUTPUT", "1080");
	auto&      run     = NewRun(env, "PPSA38500", false);
	auto&      session = run.upscaler.Session();
	Packets    game {.run = run};
	FakeBoard::g_server.there = true;
	const auto lines = [&] { return Gpu::SizeOf(run.upscaler.Images().image[Adapters::kOutput]).h; };
	run.frames.Prepare();
	run.frames.StartWorker();
	CHECK(game.Until([&] { return session.Running() && run.frames.Packets().Upscaled() > 0; }) && lines() == 2160);
	CHECK(RowOfOutput(run) == kKept && run.choices.LinesWith(run.choices.Now()) == 2160);
	g_largest = Size {1920, 1080};
	for (int i = 0; i < 5; i++) game.Send();
	CHECK(session.Running() && lines() == 2160);
	g_later = 61;
	CHECK(game.Until([&] { return session.Running() && lines() == 1080; }));
	CHECK(RowOfOutput(run).empty() && run.choices.LinesWith(run.choices.Now()) == 1080);
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(Soon([&] { return !Upscale::IsUp(session.Now()); }));
	g_pssr    = false;
	g_largest = Size {};
}

// A stop comes while it writes its commands: it says that it does not run any more, and the picture is scaled plainly.
PICTURE_TEST(RunInFrameStopsDuringACall) {
	InFrameGame g;
	CHECK(g.Runs());
	g.upscaler.meanwhile = [&] {
		g.run.changes.Apply({.upscaler = UpscalerKind::Game});
		CHECK(Soon([&] { return g.Session().Off(); }));
	};
	const auto out = g.Take();
	CHECK(out.call == nullptr && !out.before.empty() && g.Reason() == "unavailable" && g.upscaler.Owed() == 0);

	InFrameGame during; // and one during its start
	during.upscaler.at_start = [&] { during.run.changes.Apply({.upscaler = UpscalerKind::Game}); };
	during.game.Send();
	CHECK(Soon([&] { return during.upscaler.stops == 1 && during.Session().Off(); }) && during.upscaler.records == 0);
}

// Commands that are thrown away and written once more are the same ones; those that never come begin a new history. A frame whose end is not known keeps its
// commands until a later one has passed.
PICTURE_TEST(RunInFrameTakesItsCommandsBack) {
	InFrameGame g;
	CHECK(g.Runs());
	g.game.Passes(g.Take());
	std::shared_ptr<Run::Written> written;
	const auto                    once = g.Take(nullptr, &written);
	g.run.frames.TakeBack(*written);
	CHECK(g.upscaler.never.empty() && g.upscaler.Owed() == 1);
	written.reset(), g.game.sent--;
	const auto again = g.Take(nullptr, &written);
	CHECK(again.call != nullptr && again.call != once.call && again.call->va == once.call->va && again.retire_id == once.retire_id);
	g.run.frames.BufferEnds();
	CHECK(g.upscaler.never.empty() && g.upscaler.Owed() == 1);
	g.game.Passes(again);

	written.reset();
	const auto gone = g.Take(nullptr, &written);
	g.run.frames.TakeBack(*written);
	CHECK(g.upscaler.never.empty());
	g.run.frames.BufferEnds();
	CHECK(g.upscaler.never == std::vector<uint64_t> {gone.retire_id} && g.upscaler.Owed() == 0);

	const auto lost = g.Take(), later = g.Take();
	g.run.frames.OutputPassed(lost.retire_id, false);
	CHECK(g.upscaler.Owed() == 2);
	const auto next = g.Take();
	CHECK(InFrameGame::First(next) == 1); // (the picture before it may be missing)
	g.game.Passes(later);
	CHECK(g.upscaler.Owed() == 1 && g.upscaler.never.back() == lost.retire_id);
	g.game.Passes(next);
	CHECK(g.upscaler.Owed() == 0);
}

// A game whose motion offset is the change of its jitter. One packet whose offset does not fit, with another camera, is a cut: its picture is made, without a past, and
// the next one has it for its own. An offset that does not fit without that is refused; one here and one there goes on, and the player reads of it; eight end the run.
PICTURE_TEST(RunInFrameBeginsAnewAtACut) {
	namespace P = Libs::Graphics::Pssr;
	InFrameGame g;
	g_older           = true;
	float      before = 0;
	int        n      = 0;
	float      far    = 1000;
	const auto send   = [&](bool fits, bool scene = false) { // the commands of a history's first picture, its second, its third; 0: plain scaling
		if (scene) far = far == 1000 ? 500.0f : 1000.0f;
		g.game.change = [&, fits](P::Request& r, P::Extension& e) {
			e.depth_range[1]     = far;
			r.jitter[0]          = n++ % 2 == 0 ? 0.25f : -0.375f;
			e.source             = static_cast<uint32_t>(P::Source::PsmlLegacy);
			e.title_flags        = P::kReverseDepth << 15u;
			e.present           |= P::kHasMotionOffset | P::kHasPreviousJitter;
			e.previous_jitter[0] = before;
			e.motion_offset[0]   = r.jitter[0] - before + (fits ? 0.0f : 0.125f);
			before               = r.jitter[0];
		};
		const auto     out   = g.Take();
		const uint32_t words = out.call != nullptr ? InFrameGame::First(out) : 0;
		g.game.Passes(out);
		return words;
	};
	(void)send(true);
	CHECK(Soon([&] { return g.Session().Running(); }));
	for (const uint32_t words: {1u, 2u, 3u}) CHECK(send(true) == words);
	CHECK(send(false, true) == 1 && send(true) == 2 && send(true) == 3);
	CHECK(send(false, true) == 1 && send(true) == 2); // (soon after it)
	CHECK(send(false) == 0 && g.Reason() == "contract" && send(true) == 1);
	CHECK(RowOfUpscaler(g.run).empty());
	const std::string scene = "Plain scaling (softer): " + Control::WhyText({Control::Because::SceneUnusable});
	for (int i = 0; i < 4; i++) CHECK(send(false) == 0 && send(true) == 1);
	CHECK(RowOfUpscaler(g.run) == scene);
	CHECK(send(false, true) == 0); // no cut any more
	for (int i = 0; i < 7; i++) CHECK(send(false) == 0);
	CHECK(Soon([&] { return g.Session().Now().phase == Upscale::Phase::Failed; }) && RowOfUpscaler(g.run).find("is not the change of its jitter") != std::string::npos);
	g_older = false;
}

// The translator lets none of a call's commands in: the next picture begins anew. Refused once it is only that, by the translator, the upscaler or the packet's own
// check; after eight in a row it stops, and the player reads why.
PICTURE_TEST(RunInFrameStopsAfterEight) {
	using Answer = Upscale::Recorded::Answer;
	for (const int who: {0, 1, 2, 3}) { // (3: it has no commands free, for the GPU does not get through its frames)
		InFrameGame g;
		CHECK(g.Runs());
		uint32_t   words = 0; // of the last call
		const auto send  = [&](bool well) {
			g.upscaler.says = well ? Answer::Ready : who == 1 ? Answer::Refused : who == 3 ? Answer::Busy : Answer::Ready;
			g.game.change   = nullptr;
			if (who == 2 && !well) g.game.change = [](auto&, auto& e) { e.title_flags |= 4u; };
			const auto out  = g.Take(who == 0 && !well ? "a made-up check" : nullptr);
			words           = out.call != nullptr ? InFrameGame::First(out) : 0;
			g.game.Passes(out);
			return out;
		};
		for (int i = 0; i < 7; i++) CHECK((send(false).call != nullptr) == (who == 0));
		if (who != 0) CHECK(g.Reason() == (who == 1 ? "refused" : who == 2 ? "contract" : "busy"));
		const auto well = send(true);
		CHECK(well.call != nullptr && g.Session().Running() && words == 1); // (packets that were not handed over are missing, whoever is to blame)
		for (int i = 0; i < 8; i++) (void)send(false);
		if (who == 0) (void)send(true); // (the translator's answer is read at the next packet)
		CHECK(Soon([&] { return g.Session().Now().phase == Upscale::Phase::Failed; }) && g.upscaler.stops == 1);
		const std::string row = RowOfUpscaler(g.run), why = who == 0 ? "a made-up check" : who != 2 ? "a made-up reason" : "motion data is at output size";
		CHECK(row.starts_with(std::string(Control::kPlainScaling) + ": It stopped: it could not make 8 pictures in a row") && row.find(why) != std::string::npos);
		const int starts = g.upscaler.starts;
		for (int i = 0; i < 20; i++) CHECK(send(true).call == nullptr);
		CHECK(g.upscaler.starts == starts && g.Reason() == "unavailable");
	}
	// The frames that it waits for never end: it cannot stop either, and the player reads why all the same.
	InFrameGame stuck;
	CHECK(stuck.Runs());
	(void)stuck.Take();
	stuck.upscaler.says = Answer::Busy;
	for (int i = 0; i < 8; i++) (void)stuck.Take();
	CHECK(Upscale::StopAhead(stuck.Session().Now()) && stuck.upscaler.Owed() == 1);
	std::this_thread::sleep_for(std::chrono::milliseconds(600)); // (the notices look twice a second)
	const std::string row = RowOfUpscaler(stuck.run);
	CHECK(row.starts_with(std::string(Control::kPlainScaling) + ": It stopped: it could not make 8 pictures in a row") && row.ends_with("(a made-up reason)") && stuck.upscaler.stops == 0);

	// One that did what it should not is over at once.
	InFrameGame g;
	CHECK(g.Runs());
	g.upscaler.says = Answer::Broken;
	g.game.Passes(g.Take());
	CHECK(Soon([&] { return g.Session().Now().phase == Upscale::Phase::Failed; }) && RowOfUpscaler(g.run).ends_with("a made-up reason"));
}

// It says how much it takes, and starts only where there is room for that; without room it waits, as every upscaler. The game's other context, HDR say, gets one of its own.
PICTURE_TEST(RunInFrameHasItsMemory) {
	InFrameGame g;
	MemoryIs({.available = 171 + Memory::kKeepMiB - 1});
	CHECK(g.game.Until([&] { return g.Session().Now().phase == Upscale::Phase::Waiting; }));
	g.game.Send();
	CHECK(g.Reason() == "memory" && RowOfUpscaler(g.run) == std::string(Control::kPlainScaling) + ": " + kWaits);
	MemoryIs(kPlenty);
	CHECK(g.game.Until([&] { return g.Session().Running(); }, 14000));
	const int starts = g.upscaler.starts;
	g.game.Send();
	g.game.change = [](auto&, auto& e) { e.color_space = 1; };
	g.game.Send();
	CHECK(g.Reason() == "layout");
	CHECK(g.game.Until([&] { return g.upscaler.starts == starts + 1 && g.Session().Running(); }) && g.upscaler.asked.color_space == 1);
	const auto out = g.Take();
	CHECK(out.call != nullptr && InFrameGame::First(out) == 1);
	g.game.Passes(out);
}

// It fails at its start, for the last run ended badly say: the player reads its words, and it does not try again by itself. The switch for tests gets to it.
PICTURE_TEST(RunInFrameSaysWhyItDoesNotStart) {
	InFrameGame g;
	g.upscaler.refuses = "the last run with QSSR did not end cleanly";
	CHECK(g.game.Until([&] { return g.Session().Now().phase == Upscale::Phase::Failed; }));
	for (int i = 0; i < 20; i++) g.game.Send();
	CHECK(g.upscaler.starts == 1 && RowOfUpscaler(g.run) == std::string(Control::kPlainScaling) + ": It could not start: the last run with QSSR did not end cleanly");
	InFrameGame again({{"KYTY_QSSR_AGAIN", "2026-01-02T03:04:05Z"}});
	CHECK(again.Runs() && again.upscaler.asked.although == "2026-01-02T03:04:05Z");
}

// ---- Which upscaler runs where Kyty picks (control/upscalerPick.h): the real sessions, FSR 3.1.6 with the made-up server ----
namespace {
struct PickGame: InFrameGame {
	explicit PickGame(const char* chosen, Upscale::Qssr::Copy copy = Upscale::Qssr::Copy::Ready, Env more = {}): InFrameGame(With(chosen, std::move(more))) {
		FakeBoard::g_server.there = true;
		run.choices.CopyIs({.copy = copy});
	}
	~PickGame() { // (nothing stops it else: Kyty would pick another)
		{
			std::lock_guard lock(upscaler.mutex);
			upscaler.owed.clear();
		}
		run.upscaler.GameEnds();
		run.upscaler.AskStop(); // (FSR 3.1.6, which is no part of the game's frame)
	}
	static Env With(const char* chosen, Env more) {
		Env env = {{"KYTY_QSSR_PICK", "1"}, {"KYTY_UPSCALER", chosen}}; // (HLX is not set up: no KYTY_HLX_HOME)
		env.insert(env.end(), more.begin(), more.end());
		return env;
	}
	bool Runs(UpscalerKind which, int ms = 12000) { // the game plays on, and the menu ticks
		return game.Until([&] {
			run.notices.Tick();
			return run.choices.Now().upscaler == which && Session().Running() && Session().Now().kind == which;
		}, ms);
	}
	[[nodiscard]] UpscalerKind Chosen() const { return run.choices.Chosen(); }
	std::string                Row() { // (what the player reads once pictures have gone through it; the notices come twice a second at most)
		(void)game.Until([&] { return run.notices.Tick(), false; }, 1100);
		return RowOfUpscaler(run);
	}
};
const std::string kFsr3Runs = std::string(Control::UpscalerName(UpscalerKind::Fsr3)) + ": ";
} // namespace

PICTURE_TEST(RunPicksWithNothingChosen) {
	{
		PickGame g("");
		CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == UpscalerKind::Game && g.Row().empty());
	}
	PickGame g("", Upscale::Qssr::Copy::BeingChecked);
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == UpscalerKind::Game && g.Row().empty() && g.upscaler.starts == 0);
	g.run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready}); // (Kyty has looked at it meanwhile)
	CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == UpscalerKind::Game && g.Row().empty());
}
PICTURE_TEST(RunPicksWithoutACopy) {
	PickGame g("", Upscale::Qssr::Copy::None);
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == UpscalerKind::Game && g.Row().empty() && g.upscaler.starts == 0);
}
// With the store switched off nobody looks at the copy: that is the reason, and not that it is being looked at.
PICTURE_TEST(RunPicksWithoutTheStore) {
	PickGame g("", Upscale::Qssr::Copy::NotKnownYet, {{"KYTY_QSSR_STORE", "0"}});
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.upscaler.starts == 0);
	const auto against = g.run.choices.AgainstInFrame();
	CHECK(against.code == Control::Because::OffBy && against.detail == "KYTY_QSSR_STORE=0");
}
// A switch holds back the QSSR that he has chosen: what runs instead is not his choice. Where Kyty picks, FSR 3.1.6; else the game's own, until he takes that himself.
PICTURE_TEST(RunKeepsAChoiceThatIsSwitchedOff) {
	{
		PickGame g("qssr", Upscale::Qssr::Copy::NotKnownYet, {{"KYTY_QSSR_STORE", "0"}});
		CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == UpscalerKind::Qssr && g.run.choices.Kept() == UpscalerKind::Qssr && g.Row() == kFsr3Runs + "KYTY_QSSR_STORE=0 turns it off");
		g.run.changes.Apply({.upscaler = UpscalerKind::Fsr3}); // (it runs already: from now on as his)
		CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == UpscalerKind::Fsr3 && g.Row().empty());
	}
	for (const char* off: {"KYTY_QSSR", "KYTY_QSSR_STORE"}) {
		auto& run = NewRun({{"KYTY_UPSCALER", "qssr"}, {"KYTY_QSSR", "1"}, {off, "0"}});
		CHECK(run.choices.Now().upscaler == UpscalerKind::Game && !run.choices.Upscales() && run.choices.Chosen() == UpscalerKind::Qssr && run.choices.Kept() == UpscalerKind::Qssr);
		CHECK(run.changes.Refused() && !run.choices.AgainstInFrame().detail.empty());
		run.changes.Apply({.output_h = 1440}); // (another row's change)
		CHECK(run.choices.Kept() == UpscalerKind::Qssr);
		run.changes.Apply({.upscaler = UpscalerKind::Game});
		CHECK(run.choices.Kept() == UpscalerKind::Game && !run.changes.Refused());
	}
}
// HLX is not set up: another one runs, the row says why, and the choice is still his.
PICTURE_TEST(RunPicksForAChoiceThatIsNotSetUp) {
	for (const bool copy: {true, false}) {
		PickGame   g("hlx_fsr4", copy ? Upscale::Qssr::Copy::Ready : Upscale::Qssr::Copy::None);
		const auto runs = copy ? UpscalerKind::Qssr : UpscalerKind::Fsr3;
		CHECK(g.Runs(runs) && g.Chosen() == UpscalerKind::Hlx);
		CHECK(g.Row() == std::string(Control::UpscalerName(runs)) + ": " + Control::WhyText({Control::Because::FilesMissing}));
	}
}
// QSSR stops during play: FSR 3.1.6 goes on, and the player reads QSSR's reason. It tries again at his word.
PICTURE_TEST(RunPicksWhenQssrStops) {
	for (const char* chosen: {"", "qssr"}) {
		PickGame g(chosen);
		CHECK(g.Runs(UpscalerKind::Qssr));
		const auto his  = g.Chosen();
		g.upscaler.says = Upscale::Recorded::Answer::Broken;
		CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == his);
		const auto row = g.Row();
		CHECK(row.starts_with(kFsr3Runs) && row.ends_with("a made-up reason"));
		const int starts = g.upscaler.starts;
		for (int i = 0; i < 40; i++) g.game.Send(), g.run.notices.Tick();
		CHECK(g.upscaler.starts == starts && g.run.choices.Now().upscaler == UpscalerKind::Fsr3);
		g.upscaler.says = Upscale::Recorded::Answer::Ready;
		g.run.changes.TryAgain();
		CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == his && g.Row().empty());
	}
}
// The last run with it did not end in order: it does not start by itself. At the player's word it does, and its library is told of which run he knows.
PICTURE_TEST(RunPicksAfterABadEnd) {
	PickGame g("");
	g.run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready, .bad_end = "2026-01-02T03:04:05Z"});
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.upscaler.starts == 0);
	CHECK(g.Row() == kFsr3Runs + Control::WhyText({Control::Because::BadEnd}));
	for (const auto to: {UpscalerKind::Qssr, UpscalerKind::Fsr3, UpscalerKind::Qssr, UpscalerKind::Game}) { // (chosen, and the menu's own way back: no word on that run)
		g.run.changes.Apply({.upscaler = to});
		CHECK(g.run.choices.Although().empty() && g.run.choices.AgainstInFrame().code == Control::Because::BadEnd && g.run.choices.Now().upscaler == UpscalerKind::Fsr3);
	}
	g.run.changes.TryAgain();
	CHECK(g.Runs(UpscalerKind::Qssr) && g.upscaler.asked.although == "2026-01-02T03:04:05Z" && g.Row().empty() && g.Chosen() == UpscalerKind::Game);
}
// The player goes through them without a restart, and to other sizes: each starts anew, and his last word is his choice.
PICTURE_TEST(RunPicksAndThePlayerChanges) {
	PickGame g("");
	CHECK(g.Runs(UpscalerKind::Qssr));
	g.run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.Chosen() == UpscalerKind::Fsr3 && g.upscaler.stops == 1 && g.Row().empty());
	g.run.changes.Apply({.upscaler = UpscalerKind::Qssr});
	CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == UpscalerKind::Qssr);
	int starts = g.upscaler.starts;
	g.run.changes.Apply({.output_h = 1440});
	CHECK(g.game.Until([&] { return g.upscaler.starts > starts && g.Session().Running(); }) && g.upscaler.asked.makes == Size(2560, 1440) && g.Chosen() == UpscalerKind::Qssr);
	g.run.changes.Apply({.upscaler = UpscalerKind::Hlx}); // (not set up)
	CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == UpscalerKind::Hlx && g.Row().starts_with(std::string(Control::UpscalerName(UpscalerKind::Qssr)) + ": "));
	g.run.changes.Apply({.upscaler = UpscalerKind::Game}); // (none any more)
	CHECK(g.Runs(UpscalerKind::Qssr) && g.Chosen() == UpscalerKind::Game && g.Row().empty());
}
// His word on a run that did not end in order counts until QSSR has run, not only for the start that finds no room for it; and not for another such run.
PICTURE_TEST(RunKeepsHisWordOnABadEnd) {
	const std::string when = "2026-01-02T03:04:05Z";
	PickGame          g("qssr", Upscale::Qssr::Copy::NotKnownYet, {{"KYTY_QSSR_AGAIN", when.c_str()}});
	CHECK(g.run.choices.AlthoughKept() == when); // (nobody knows yet how it ended)
	g.run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready, .bad_end = "2026-02-02T03:04:05Z"});
	CHECK(g.run.choices.AlthoughKept().empty());
	g.run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready});
	CHECK(g.run.choices.AlthoughKept().empty());
	g.run.choices.CopyIs({.copy = Upscale::Qssr::Copy::Ready, .bad_end = when});
	g.upscaler.refuses = "a made-up reason";
	CHECK(g.game.Until([&] { return g.run.notices.Tick(), g.upscaler.starts > 0 && g.run.choices.Now().upscaler == UpscalerKind::Fsr3; }) && g.run.choices.AlthoughKept() == when);
	g.upscaler.refuses.clear();
	g.run.changes.TryAgain();
	CHECK(g.Runs(UpscalerKind::Qssr) && g.run.choices.AlthoughKept().empty());
}
// The first thing that he does is to change another row, before Kyty has looked at the start: what the start asked for is still his choice, not Kyty's pick for it.
PICTURE_TEST(RunPicksAfterTheMenuWasFirst) {
	for (const auto& [chosen, his]: {std::pair {"hlx_fsr4", UpscalerKind::Hlx}, {"fsr3", UpscalerKind::Fsr3}, {"", UpscalerKind::Game}}) {
		PickGame g(chosen);
		g.run.changes.Apply({.output_h = 1440});
		CHECK(g.Chosen() == his);
		CHECK(g.Runs(his == UpscalerKind::Fsr3 ? UpscalerKind::Fsr3 : UpscalerKind::Qssr) && g.Chosen() == his && g.run.choices.Now().output_h == 1440);
	}
}
// There is no room for QSSR, and none for FSR 3.1.6, which needs more at every size: Kyty does not go on to that one, and QSSR comes when there has been room for a while.
PICTURE_TEST(RunPicksWithoutRoom) {
	PickGame   g("qssr", Upscale::Qssr::Copy::Ready, {{"KYTY_UPSCALE_OUTPUT", "1080"}});
	for (const int render: {1080, 1440, 2160}) {
		for (const int output: {1080, 1440, 2160}) {
			CHECK(render > output || g.run.upscaler.NeedMiB(UpscalerKind::Qssr, render, output) < g.run.upscaler.NeedMiB(UpscalerKind::Fsr3, render, output)); // (else this expects the wrong thing)
		}
	}
	MemoryIs({.available = 170 + Memory::kKeepMiB}); // (the library asks for 171: MadeUpInFrame)
	CHECK(g.game.Until([&] { return g.run.notices.Tick(), g.Session().Now().phase == Upscale::Phase::Waiting; }));
	CHECK(g.run.choices.Now().upscaler == UpscalerKind::Qssr && g.Chosen() == UpscalerKind::Qssr);
	MemoryIs(kPlenty);
	CHECK(g.Runs(UpscalerKind::Qssr, 20000));
}
// The run script and Kyty make the same of a start: the table says how, and the script's own test has run it with the same lines.
namespace {
std::string CodeOfUpscaler() { // why not the one asked for, as the row has it
	for (const auto& f: Control::RunningFallbacks().All()) {
		if (f.row == "upscaler" && Control::FallbackLasting(f)) return f.code == Control::Because::OffBy || f.code == Control::Because::StillATest ? "switch" : Control::Catalog::kFallbackReasons[static_cast<size_t>(f.code)].code;
	}
	return "-";
}
template <int part>
void UpscalerAtTheStart() {
	std::ifstream in(KYTY_UPSCALER_STARTS);
	int           n = 0;
	for (std::string line; std::getline(in, line);) {
		if (line.empty() || line[0] == '#' || n++ % 3 != part) continue;
		std::istringstream words(line);
		std::string        title, settings, menu, bar, base, upscaler, sized, runs, why;
		words >> title >> settings >> menu >> bar >> base >> upscaler >> sized >> bar >> runs >> why;
		CHECK(!words.fail());
		std::vector<std::pair<std::string, std::string>> handed;
		while (!settings.empty() && settings != "-") { // (what the script hands over; the menu file is in `upscaler`)
			const auto to = settings.find(','), at = settings.find('=');
			handed.emplace_back(settings.substr(0, at), settings.substr(at + 1, to == std::string::npos ? to : to - at - 1));
			settings = to == std::string::npos ? "" : settings.substr(to + 1);
		}
		Env env = {{"KYTY_QSSR_PICK", "1"}};
		for (const auto& [name, value]: handed) env.emplace_back(name.c_str(), value);
		const auto given = [](const std::string& word) { return word == "-" ? std::string() : word; };
		env.emplace_back("KYTY_PSSR_BASE", given(base)), env.emplace_back("KYTY_UPSCALER", given(upscaler));
		for (const auto& [name, value]: env) setenv(name, value.c_str(), 1);
		// (as pssrUnlockInstall.h decides it, before the game's code runs)
		const bool path = base == "1" && (Control::StartUpscalerOfThisProcess() != UpscalerKind::Game || Control::PicksUpscalerOfThisProcess());
		const auto kind = Control::UpscalerOfKey(runs);
		bool       well = false;
		if (path) {
			PickGame g("", Upscale::Qssr::Copy::Ready, env);
			well = g.Runs(kind) && (g.Row(), CodeOfUpscaler() == why);
		} else {
			auto& run = NewRun(env);
			(void)RowOfUpscaler(run);
			well = (run.choices.Upscales() ? run.choices.Now().upscaler : UpscalerKind::Game) == kind && CodeOfUpscaler() == why;
		}
		if (!well) std::fprintf(stderr, "upscaler-start.txt: %s\n(the path is %s; the row's reason: %s)\n", line.c_str(), path ? "open" : "closed", CodeOfUpscaler().c_str());
		CHECK(well && (sized == "?" || (sized == "yes") == (kind != UpscalerKind::Game)));
	}
	CHECK(n > 20);
}
} // namespace
PICTURE_TEST(UpscalerAtTheStart1) { UpscalerAtTheStart<0>(); }
PICTURE_TEST(UpscalerAtTheStart2) { UpscalerAtTheStart<1>(); }
PICTURE_TEST(UpscalerAtTheStart3) { UpscalerAtTheStart<2>(); }

// The choice has changed to it, and the one before it still runs: that one stops, and nobody asks an upscaler that has never been started.
PICTURE_TEST(RunInFrameBehindAnother) {
	PickGame g(Control::UpscalerKey(UpscalerKind::Fsr3));
	CHECK(g.Runs(UpscalerKind::Fsr3) && g.run.upscaler.InFrame() == nullptr);
	g.run.choices.Change([](Control::Choices& c) { c.upscaler = UpscalerKind::Qssr; }); // (without the word that Changes gives before and after)
	const auto out = g.Take();
	CHECK(out.call == nullptr && g.Reason() == "layout" && Upscale::StopAhead(g.Session().Now()));
	g.game.Passes(out);
	CHECK(g.Runs(UpscalerKind::Qssr));
}

// With the part switched off "Game" is what it was: nothing of Kyty's runs.
PICTURE_TEST(RunPicksNothing) {
	for (const char* off: {"KYTY_QSSR", "KYTY_QSSR_PICK"}) {
		PickGame g("", Upscale::Qssr::Copy::Ready, {{off, "0"}});
		for (int i = 0; i < 300; i++) g.game.Send(), g.run.notices.Tick(), std::this_thread::sleep_for(std::chrono::milliseconds(3));
		CHECK(g.run.choices.Now().upscaler == UpscalerKind::Game && g.upscaler.starts == 0 && g.Session().Off());
	}
}

// The game ends in order: it is stopped first. A GPU that does not finish leaves it as it is.
PICTURE_TEST(RunInFrameEndsWithTheGame) {
	InFrameGame g;
	CHECK(g.Runs());
	const auto  out = g.Take();
	std::thread gpu([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		g.run.frames.OutputPassed(out.retire_id, true);
	});
	g.run.upscaler.GameEnds();
	gpu.join();
	CHECK(g.upscaler.stops == 1 && g.Session().Off());
	const int starts = g.upscaler.starts;
	for (int i = 0; i < 20; i++) g.game.Send();
	CHECK(g.upscaler.starts == starts);

	InFrameGame hangs;
	CHECK(hangs.Runs());
	(void)hangs.Take();
	hangs.run.upscaler.GameWillEnd();
	CHECK(Upscale::StopAhead(hangs.Session().Now()));
	std::this_thread::sleep_for(std::chrono::milliseconds(1200)); // (what else has to end)
	const auto began = std::chrono::steady_clock::now();
	hangs.run.upscaler.GameEnds();
	const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
	CHECK(hangs.upscaler.stops == 0 && waited > 0.5 && waited < 1.2); // (two seconds from the word on, not from here)
	NewRun({}).upscaler.GameEnds(); // (nothing of the kind)
	hangs.run.upscaler.EndsWithTheGpuIdle(); // a signal, and the GPU got through it after all
	CHECK(hangs.upscaler.idle_ends == 1 && hangs.upscaler.stops == 0);
	NewRun({}).upscaler.EndsWithTheGpuIdle();

	// The process goes on to its own way out, where the GPU is stopped: idle then, and the end was in order. After a failed check of Kyty's it was not.
	InFrameGame drains;
	CHECK(drains.Runs());
	(void)drains.Take();
	drains.run.upscaler.GameEndedWithTheGpuIdle();
	CHECK(drains.upscaler.idle_ends == 0 && drains.Session().Running());
	drains.run.upscaler.GameWillEnd();
	CHECK(drains.upscaler.idle_ends == 0);
	drains.run.upscaler.GameEndedWithTheGpuIdle();
	CHECK(drains.upscaler.idle_ends == 1 && drains.upscaler.stops == 0);

	// Amid its start, while that waits for frame generation to give way: the start is over at once, and nothing of it is left.
	InFrameGame starts_late;
	starts_late.upscaler.at_start = [&] { starts_late.run.upscaler.EndsWithTheGpuIdle(); };
	CHECK(starts_late.game.Until([&] { return starts_late.Session().Now().phase == Upscale::Phase::Failed; }));
	CHECK(starts_late.Session().RunsOn().why == "the game ends" && starts_late.upscaler.records == 0);
}

// Frame generation gets depth and motion of each picture that it makes, without a gate. The Sharpening row's steps are the filter's; "Game" leaves it to the upscaler.
PICTURE_TEST(RunInFrameBesideFrameGen) {
	InFrameGame g;
	CHECK(g.Runs());
	g.run.changes.SetFrameGen(FrameGenMode::Fsr3);
	CHECK(g.game.Until([&] { return g.run.guides.Stage().Runs(); }));
	g.game.change = [](auto&, auto& e) { e.title_flags |= 8u, e.sharpness = 0.5f; }; // (which the other upscalers do not take, nor frame generation)
	const auto asks = g.Take();
	CHECK(asks.call != nullptr && asks.before.empty() && g.upscaler.last.sharpen);
	g.game.Passes(asks);
	g.game.change = nullptr;
	const auto out = g.Take();
	CHECK(out.call != nullptr && out.gate == 0 && !out.before.empty() && out.id == out.retire_id && !out.call->instead.empty());
	g.game.Passes(out);
	FrameGen::GuideFrame got;
	bool                 there = false; // (they can be taken once)
	CHECK(Soon([&] { return there = there || g.run.guides.Take(0, out.id, &got, out.id); }) && got.seq == out.id);
	g.run.guides.Release(got.set);
	g.run.changes.SetFrameGen(FrameGenMode::Off);

	g.game.change = [](auto&, auto& e) { e.title_flags |= 8u, e.sharpness = 0.5f; };
	g.run.changes.SetSharpen(6);
	g.game.Passes(g.Take());
	CHECK(!g.upscaler.last.sharpen && g_filter_sharpens && g_sharpen == 6);
}

// A switch does not allow it, or the game has no place for it: the game's own upscaler runs, nothing starts, and the player reads why.
namespace {
constexpr int kAsItIs = 99; // the level that the run began with
}
PICTURE_TEST(RunInFrameOnlyWhereItMay) {
	const auto row = [](const Env& env, bool pssr, UpscalerKind chosen) {
		g_in_frame = nullptr;
		g_pssr     = pssr;
		Env all    = {{"KYTY_NATIVE_PSSR", pssr ? "hlx-hdr" : ""}, {"KYTY_UPSCALER", "qssr"}};
		all.insert(all.end(), env.begin(), env.end());
		auto& run = NewRun(all);
		CHECK(run.choices.Now().upscaler == chosen && run.choices.Upscales() == (pssr && chosen != UpscalerKind::Game));
		if (!pssr) {
			Proves(run);
			CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = run.choices.Upscales(), .checked = true, .run = run.upscaler.Session().Now()}) == Adapters::Admission::No);
		}
		g_pssr = false;
		return RowOfUpscaler(run);
	};
	const std::string own = std::string(Control::UpscalerName(UpscalerKind::Game)) + ": ";
	CHECK(row({}, false, UpscalerKind::Game).starts_with(own + (Control::Catalog::kQssrOn ? "KYTY_QSSR=0 " : "It is still a test. KYTY_QSSR=1 ")));
	CHECK(row({{"KYTY_QSSR", "1"}, {"KYTY_QSSR_PSSR", "0"}, {"KYTY_QSSR_TAA", "0"}}, false, UpscalerKind::Game) == own + "KYTY_QSSR_PSSR=0 turns it off");
	CHECK(row({{"KYTY_QSSR", "1"}, {"KYTY_QSSR_STORE", "0"}}, false, UpscalerKind::Game) == own + "KYTY_QSSR_STORE=0 turns it off");
	(void)row({{"KYTY_QSSR", "1"}}, true, UpscalerKind::Qssr);
	// The way itself is what is missing: the one of the two that the game takes is off, or it takes neither.
	CHECK(row({{"KYTY_QSSR", "1"}, {"KYTY_QSSR_TAA", "0"}}, false, UpscalerKind::Qssr) == own + "KYTY_QSSR_TAA=0 turns it off");
	CHECK(row({{"KYTY_QSSR", "1"}, {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}}, false, UpscalerKind::Qssr) == own + "QSSR needs one fixed size");
	const auto no_place = [](const Env& env, bool pssr, int level) {
		g_pssr    = pssr;
		Env all   = {{"KYTY_NATIVE_PSSR", pssr ? "hlx-hdr" : ""}, {"KYTY_UPSCALER", "qssr"}, {"KYTY_QSSR", "1"}};
		all.insert(all.end(), env.begin(), env.end());
		auto& run = NewRun(all);
		if (level != kAsItIs) run.choices.Change([&](Control::Choices& c) { c.level = level; });
		const auto why = run.choices.NoPlaceInFrame().code;
		CHECK(run.choices.Upscales() == (why == Control::Because::None));
		g_pssr = false;
		return why;
	};
	CHECK(no_place({}, false, kAsItIs) == Control::Because::None && no_place({}, true, kAsItIs) == Control::Because::None);
	CHECK(no_place({{"KYTY_QSSR_PSSR", "0"}}, false, kAsItIs) == Control::Because::None && no_place({{"KYTY_QSSR_PSSR", "0"}}, true, kAsItIs) == Control::Because::OffBy);
	CHECK(no_place({{"KYTY_QSSR_TAA", "0"}}, true, kAsItIs) == Control::Because::None);
	CHECK(no_place({}, false, 0) == Control::Because::SizeRefused && no_place({}, false, Titles::kNoLevel) == Control::Because::NeedsFixed);
}

namespace {
// A game that is upscaled on one of the three ways, a frame at a time, as RECORD, MARK and PRESENT go through it.
struct AnyRoute {
	enum class Way { InPlace, LastPass, Packets };
	Way           way;
	Run::GameRun& run;
	Packets       packets {.run = run};
	uint64_t      sent = 0, after = 0, guides = 0, resets = 0, follows = 0; // (frame generation begins anew at a number that is left out)
	std::function<void(Adapters::CapturedFrame&)> change = {}; // of a frame of its TAA

	static Run::GameRun& New(Way way) {
		const std::string profile = std::string(KYTY_TITLE_PROFILES) + (way == Way::InPlace ? "/PPSA01341-01.007.000-d499226cdc4b.json" : "/PPSA38500-01.002.001-4a8b2d1dc72d.json");
		g_pssr                    = way == Way::Packets;
		auto& run = way == Way::Packets    ? NewRun(For4K(WithPackets("fsr3")), "PPSA38500", false)
		            : way == Way::LastPass ? NewRun(For4K({}))
		                                   : NewRun(For4K({{"KYTY_UPSCALER_PROFILE", profile}, {"KYTY_RENDER_PRESET_PATCH", ""}}), "PPSA01341");
		if (way == Way::Packets) {
			run.frames.Prepare();
		} else {
			run.title.ReadCalibration();
			Proves(run);
			run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
			CHECK(!run.title.Calibrating() && run.choices.UpscalesAtLastPass() == (way == Way::LastPass));
			if (way == Way::LastPass) (void)run.title.DrewLastPass(Adapters::Composite::LastPass::Sdr); // (an upscaler starts once it was seen)
		}
		run.frames.StartWorker();
		return run;
	}
	void Frame() {
		uint64_t id = 0;
		if (way == Way::Packets) {
			packets.Send();
			id = SequenceOf(run.frames);
		} else {
			auto s           = std::make_shared<Adapters::CapturedFrame>(TaaFrame());
			s->packet        = 0x9000 + ++sent;
			s->shader        = 7;
			if (change) change(*s);
			s->n.jitter[0]   = 0;
			s->for_last_pass = run.choices.UpscalesAtLastPass();
			CHECK(s->for_last_pass == (way == Way::LastPass));
			s->id = s->for_last_pass ? sent : ++SequenceOf(run.frames);
			std::shared_ptr<Run::Written> written;
			Run::Boundary                 out;
			QueueOf(run.frames, s);
			(void)run.frames.TakeBoundary(s->packet, s->shader, false, &out, Run::WrittenNow(&written));
			if (sent % 5 == 0) { // (the commands are thrown away and written once more: the same frame, with the same number)
				run.frames.TakeBack(*written);
				const uint64_t first = std::exchange(out, {}).id;
				(void)run.frames.TakeBoundary(s->packet, s->shader, false, &out, Run::WrittenNow(&written));
				run.frames.BufferEnds();
				CHECK(out.id == first);
			}
			if (out.id != 0) run.frames.InputsPassed(out.id, true);
			PassesTheImages(run, out);
			id = out.id;
			run.guides.Stage().FlipPassed();
		}
		FrameGen::GuideFrame got;
		bool                 there = false;
		if (id != 0 && run.guides.Stage().Runs()) (void)Soon([&] { return there = there || run.guides.Take(after, id, &got, id); }, 20); // (the worker says that they are made)
		if (!there) return;
		CHECK(got.seq == id && id > after);
		follows += id == after + 1 ? 1 : 0;
		after = id;
		guides++, resets += got.reset ? 1 : 0;
		run.guides.Release(got.set);
	}
	template <class Done>
	bool Until(Done done, int ms = 14000) {
		const auto ends = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (!done() && std::chrono::steady_clock::now() < ends) {
			Frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		return done();
	}

private:
	static uint64_t& SequenceOf(Run::Frames& f);
	static void      QueueOf(Run::Frames& f, std::shared_ptr<Adapters::CapturedFrame> s);
};
template <auto Sequence, auto Queue, auto Handover>
struct OpenRecord {
	friend void RecordTaaRun(Run::Frames& f) { (f.*Handover).NextRun(true); }
	friend uint64_t& RecordSequence(Run::Frames& f) { return f.*Sequence; }
	friend void      RecordQueue(Run::Frames& f, std::shared_ptr<Adapters::CapturedFrame> s) { (f.*Queue)(std::move(s)); }
};
template struct OpenRecord<&Run::Frames::sequence_, &Run::Frames::Queue, &Run::Frames::handover_>;
void      RecordTaaRun(Run::Frames& f); // the scene's TAA, as it is noted where its dispatch is read
uint64_t& RecordSequence(Run::Frames& f);
void      RecordQueue(Run::Frames& f, std::shared_ptr<Adapters::CapturedFrame> s);
uint64_t& AnyRoute::SequenceOf(Run::Frames& f) { return RecordSequence(f); }
void      AnyRoute::QueueOf(Run::Frames& f, std::shared_ptr<Adapters::CapturedFrame> s) { RecordQueue(f, std::move(s)); }
} // namespace

// ---- The same upscaler at the game's last pass, in the place of its TAA ----
namespace {
// A game whose TAA is upscaled at its last pass, a draw that the test looks at frame by frame. In HDR, unless it is told otherwise.
struct LastPassGame {
	struct Shown { // one frame
		Run::Boundary at_taa, at_draw;
		bool          taken = false;
		uint64_t      table = 0; // what the draw reads instead of its own; 0: its own
	};
	MadeUpInFrame& upscaler = *new MadeUpInFrame; // (as the emulator's, never freed)
	Run::GameRun&  run;
	uint64_t       sent = 0, runs = 0; // frames; the last one whose TAA has been noted
	bool           hdr  = true;
	std::function<void(Adapters::CapturedFrame&)> change = {}; // of what its TAA gets

	explicit LastPassGame(const Env& more = {}): run(New(&upscaler, more)) {
		run.title.ReadCalibration();
		Proves(run);
		run.frames.Prepare();
		run.frames.StartWorker();
	}
	~LastPassGame() {
		run.changes.SetFrameGen(FrameGenMode::Off);
		run.changes.Apply({.upscaler = UpscalerKind::Game});
		{
			std::lock_guard lock(upscaler.mutex);
			upscaler.owed.clear();
		}
		CHECK(Soon([&] { return !Upscale::IsUp(Session().Now()) && Session().Now().phase != Upscale::Phase::Starting; }));
	}
	static Run::GameRun& New(MadeUpInFrame* upscaler, const Env& more) {
		static auto& kept = *new std::vector<MadeUpInFrame*>;
		kept.push_back(upscaler);
		g_in_frame = upscaler;
		Env env    = {{"KYTY_NATIVE_PSSR", ""}, {"KYTY_UPSCALER", "qssr"}, {"KYTY_QSSR", "1"}};
		env.insert(env.end(), more.begin(), more.end());
		auto& run                      = NewRun(env);
		PictureTests::FakeKfd::The().va = 0x612345600000ull; // (a buffer begins at a whole 2 MiB)
		return run;
	}
	Upscale::Session& Session() { return run.upscaler.Session(); }
	Shown             Take(const char* refused = nullptr, std::shared_ptr<Run::Written>* written = nullptr) {
		std::shared_ptr<Run::Written> its;
		auto* const                   to = written != nullptr ? written : &its;
		auto                          s  = std::make_shared<Adapters::CapturedFrame>(TaaFrame());
		s->packet        = 0x9000 + ++sent;
		s->shader        = 7;
		s->n.jitter[0]   = 0.25f;
		s->for_last_pass = run.choices.UpscalesAtLastPass();
		s->id            = sent;
		if (change) change(*s);
		if (sent > std::exchange(runs, sent)) RecordTaaRun(run.frames); // (a frame whose commands are written once more has run once)
		Shown out;
		RecordQueue(run.frames, s);
		(void)run.frames.TakeBoundary(s->packet, s->shader, false, &out.at_taa, Run::WrittenNow(to));
		Draw(&out, to);
		InFrameGame::Answers(out.at_draw, refused);
		return out;
	}
	void Draw(Shown* out, std::shared_ptr<Run::Written>* written) {
		const auto& pass   = *run.title.Profile().last_pass;
		const auto& inputs = pass.inputs;
		const auto  scene  = Gpu::LinearTexture(0x7300000000ull, 2560, 1440, hdr ? pass.hdr->scene_format : pass.sdr.scene_format);
		const float size[] = {2560, 1440};
		const auto  points = [](auto& words, uint32_t at, const void* to) {
			const uint64_t va = reinterpret_cast<uint64_t>(to);
			std::memcpy(words.data() + at / 4u, &va, sizeof(va));
		};
		std::memcpy(constants.data(), size, sizeof(size));
		std::memcpy((inputs.scene_in_constants ? constants : table).data() + inputs.scene / 4u, scene.fields, sizeof(scene.fields));
		points(table, inputs.constants, constants.data());
		std::array<uint32_t, 16> ud {};
		points(ud, inputs.user_data * 4u, table.data());
		const uint64_t shader = PictureTests::FakeShader(hdr ? 2 : 1, hdr ? pass.hdr->shader : pass.sdr.shader);
		out->taken = run.frames.TakeComposite(0xa000 + sent, shader, ud.data(), 0xffff, &out->at_draw, &out->table, Run::WrittenNow(written));
	}
	void Marks(const Shown& out, bool draw_too = true) { // the GPU: the TAA, what is before the draw, and the draw itself with what it reads
		GpuMarks(run, Upscale::ImageWork::EarlyCopies, out.at_taa.early_copies);
		if (out.at_draw.id != 0) run.frames.InputsPassed(out.at_draw.id, true);
		if (out.at_draw.retire_id != 0) run.frames.OutputPassed(out.at_draw.retire_id, true);
		if (draw_too && (out.table != 0 || out.at_draw.reads_images)) GpuMarks(run, Upscale::ImageWork::Frame, out.at_draw.id);
		if (draw_too) run.guides.Stage().FlipPassed();
	}
	template <class Done>
	bool Until(Done done, int ms = 12000) {
		const auto ends = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (!done() && std::chrono::steady_clock::now() < ends) {
			Marks(Take());
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return done();
	}
	bool Runs() {
		return Until([&] { return Session().Running(); }) && Soon([&] { return upscaler.Owed() == 0; });
	}
	[[nodiscard]] Gpu::Texture Reads(const Shown& out) const { // the scene of the draw
		const auto&     inputs = run.title.Profile().last_pass->inputs;
		const auto&     page   = run.page.Page();
		const auto      words  = [&](uint64_t va) { return page.Cpu() + (va - page.Va()); };
		uint64_t        from   = out.table;
		if (inputs.scene_in_constants) std::memcpy(&from, words(from) + inputs.constants, sizeof(from));
		Gpu::Texture t {};
		std::memcpy(t.fields, words(from) + inputs.scene, sizeof(t.fields));
		return t;
	}

private:
	std::array<uint32_t, 256> table {}, constants {}; // the game's
};
bool SameImage(const std::array<uint32_t, 8>& a, const Gpu::Texture& b) {
	return std::ranges::equal(a, b.fields);
}
} // namespace

// The upscaler is called before the draw, reads the scene where the game has it and Kyty's copies of depth and motion, and makes an image that the draw reads as its
// scene. Nothing waits at a gate, and the plain scaling into the same image stands by. The game's TAA is left out, so the upscaler gets its jitter.
PICTURE_TEST(RunInFrameAtTheLastPass) {
	LastPassGame g;
	const auto   first = g.Take(); // (nothing runs yet: the game's own picture, and the start)
	CHECK(!first.taken && first.table == 0 && first.at_draw.call == nullptr && !first.at_taa.skip_dispatch);
	g.Marks(first);
	CHECK(g.Runs() && g.upscaler.starts == 1);
	CHECK(g.upscaler.asked.output == Size(3840, 2160) && g.upscaler.asked.makes == Size {} && g.upscaler.asked.color_space == 0);
	const auto&    images = g.run.upscaler.Images().image;
	const uint32_t scene  = g.run.title.Profile().last_pass->hdr->scene_format;
	const uint64_t bytes  = Gpu::TiledBytes({2560, 1440}, Gpu::kR32f) + Gpu::TiledBytes({2560, 1440}, Gpu::kRg16f) + Gpu::TiledBytes({3840, 2160}, scene);
	CHECK(Gpu::SizeOf(images[Adapters::kOutput]) == Size(3840, 2160) && Gpu::FormatOf(images[Adapters::kOutput]) == scene && images[Adapters::kOutput].TileMode() == Libs::Graphics::Prospero::TileMode::kRenderTarget);
	CHECK(g.run.upscaler.HoldsMiB() == static_cast<long>(((171ull << 20u) + bytes + kMiB - 1) / kMiB));
	CHECK(Control::LastPassImagesMiB(1440, 2160, scene) == static_cast<int>((bytes + kMiB - 1) / kMiB)); // (what the menu counts beforehand)
	uint64_t before = 0;
	for (const uint32_t words: {0u, 0u, 3u, 3u}) { // (the first ones may have gone to Until)
		const auto out = g.Take();
		CHECK(out.taken && out.at_taa.early_copies != 0 && out.at_draw.call != nullptr && out.at_draw.gate == 0 && out.at_draw.before.empty() && out.at_draw.after.empty());
		CHECK(out.at_draw.reads_later && out.at_draw.id == out.at_draw.retire_id && (before == 0 || out.at_draw.id == before + 1));
		CHECK(!out.at_draw.call->instead.empty() && out.at_draw.call->behind.empty() && (words == 0 || InFrameGame::First(out.at_draw) == words));
		const auto& asked = g.upscaler.last;
		CHECK(asked.render == Size(2560, 1440) && SameImage(asked.color, Gpu::LinearTexture(0x7300000000ull, 2560, 1440, scene)));
		CHECK(SameImage(asked.depth, images[Adapters::kDepth]) && SameImage(asked.motion, images[Adapters::kMotion]) && SameImage(asked.output, images[Adapters::kOutput]));
		CHECK(asked.exposure == Upscale::InFramePicture::Image {} && asked.particle_mask == Upscale::InFramePicture::Image {} && asked.near_plane <= asked.far_plane);
		CHECK(out.table != 0 && SameImage(asked.output, g.Reads(out)) && g.upscaler.Owed() == 1);
		g.Marks(out);
		CHECK(g.upscaler.Owed() == 0);
		before = out.at_draw.id;
	}
	CHECK(RowOfUpscaler(g.run).empty() && g.run.upscaler.MadeLines() == 2160);

	// The player goes back: it stops behind its last picture, and its images stay until the draw has read that.
	auto&      kfd   = PictureTests::FakeKfd::The();
	const int  freed = kfd.freed;
	const auto last  = g.Take();
	g.run.changes.Apply({.upscaler = UpscalerKind::Game});
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(g.upscaler.stops == 0 && g.Session().Now().phase == Upscale::Phase::Draining);
	g.Marks(last, false);
	CHECK(Soon([&] { return g.upscaler.stops == 1; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(kfd.freed == freed);
	g.Marks(last);
	CHECK(Soon([&] { return kfd.freed == freed + 1 && g.Session().Off(); }) && g.run.upscaler.MadeLines() == 0);
	const auto own = g.Take();
	CHECK(!own.taken && own.table == 0 && !own.at_taa.skip_dispatch);
}

// "Upscale to": it is asked for the smaller picture, and the draw, which takes any size, stretches it.
PICTURE_TEST(RunInFrameAtTheLastPassMakesASmallerPicture) {
	LastPassGame g({{"KYTY_UPSCALE_OUTPUT", "1440"}});
	CHECK(g.Runs() && g.upscaler.asked.output == Size(2560, 1440) && g.upscaler.asked.makes == Size {});
	const auto out = g.Take();
	CHECK(out.at_draw.call != nullptr && out.at_draw.call->behind.empty() && Gpu::SizeOf(g.Reads(out)) == Size(2560, 1440) && g.run.upscaler.MadeLines() == 1440);
	g.Marks(out);
}

// None of its commands get in, for the translator, or it itself, says no: the draw then reads the scene scaled plainly, never an old picture. The next picture begins
// a new history; after eight in a row it stops, the game's own TAA is back, and the player reads why.
PICTURE_TEST(RunInFrameAtTheLastPassStopsAfterEight) {
	using Answer = Upscale::Recorded::Answer;
	for (const bool translator: {true, false}) {
		LastPassGame g;
		CHECK(g.Runs());
		const auto send = [&](bool well) {
			g.upscaler.says = !translator && !well ? Answer::Refused : Answer::Ready;
			const auto out  = g.Take(translator && !well ? "a made-up check" : nullptr);
			g.Marks(out);
			return out;
		};
		for (int i = 0; i < 7; i++) {
			const auto out = send(false);
			CHECK(out.taken && out.table != 0 && (out.at_draw.call != nullptr) == translator);
			CHECK(translator ? !out.at_draw.call->instead.empty() : !out.at_draw.before.empty() && out.at_draw.retire_id == 0);
			CHECK(SameImage(g.upscaler.last.output, g.Reads(out)));
		}
		const auto well = send(true);
		CHECK(well.at_draw.call != nullptr && InFrameGame::First(well.at_draw) == 1 && g.Session().Running() && g.upscaler.Owed() == 0);
		for (int i = 0; i < 8; i++) (void)send(false);
		if (translator) (void)send(true); // (its answer is read at the next frame)
		CHECK(Soon([&] { return g.Session().Now().phase == Upscale::Phase::Failed; }) && g.upscaler.stops == 1);
		const std::string row = RowOfUpscaler(g.run);
		CHECK(row.starts_with(std::string(Control::UpscalerName(UpscalerKind::Game)) + ": It stopped: it could not make 8 pictures in a row"));
		CHECK(row.find(translator ? "a made-up check" : "a made-up reason") != std::string::npos);
		const auto own = send(true);
		CHECK(!own.taken && own.table == 0 && !own.at_taa.skip_dispatch && g.upscaler.starts == 1);
	}
}

// Commands that are thrown away and written once more are the same picture's; those that never come begin a new history, and hold nothing.
PICTURE_TEST(RunInFrameAtTheLastPassTakesItsCommandsBack) {
	LastPassGame g;
	CHECK(g.Runs());
	g.Marks(g.Take());
	std::shared_ptr<Run::Written> written;
	const auto                    once = g.Take(nullptr, &written);
	g.run.frames.TakeBack(*written);
	written.reset(), g.sent--;
	const auto again = g.Take(nullptr, &written);
	CHECK(again.at_draw.call != nullptr && again.at_draw.call->va == once.at_draw.call->va && again.at_draw.id == once.at_draw.id && InFrameGame::First(again.at_draw) != 1);
	g.run.frames.BufferEnds();
	CHECK(g.upscaler.never.empty() && g.upscaler.Owed() == 1);
	g.Marks(again);

	written.reset();
	const auto gone = g.Take(nullptr, &written);
	g.run.frames.TakeBack(*written);
	g.run.frames.BufferEnds();
	CHECK(g.upscaler.never == std::vector<uint64_t> {gone.at_draw.id} && g.upscaler.Owed() == 0);
	const auto next = g.Take();
	CHECK(next.at_draw.call != nullptr && InFrameGame::First(next.at_draw) == 1);
	g.Marks(next);
	const int freed = PictureTests::FakeKfd::The().freed;
	g.run.changes.Apply({.upscaler = UpscalerKind::Game}); // (and the images do not wait for the frame that never came)
	CHECK(Soon([&] { return g.Session().Off() && PictureTests::FakeKfd::The().freed == freed + 1; }));
}

// There is no memory for it, or not for its images: it waits (and starts again as in RunInFrameHasItsMemory), or says so, and holds
// nothing; the game's own TAA shows.
PICTURE_TEST(RunInFrameAtTheLastPassHasItsMemory) {
	LastPassGame g;
	MemoryIs({.available = 171 + 48 + Memory::kKeepMiB - 1}); // (enough for the upscaler alone)
	CHECK(g.Until([&] { return g.Session().Now().phase == Upscale::Phase::Waiting; }));
	const auto waits = g.Take();
	CHECK(!waits.taken && waits.table == 0 && RowOfUpscaler(g.run).ends_with(kWaits));
	g.Marks(waits);

	LastPassGame none; // (there is plenty again)
	CHECK(none.run.page.Open()); // (it is made first)
	PictureTests::FakeKfd::The().refuse = true;
	CHECK(none.Until([&] { return none.Session().Now().phase == Upscale::Phase::Failed; }) && !none.upscaler.runs);
	CHECK(RowOfUpscaler(none.run).ends_with("It could not start: its images could not be made"));
	PictureTests::FakeKfd::The().refuse = false;
}

// Its colours are known in HDR alone: with the SDR last pass nothing starts and the player reads why. The game's switch to HDR in play is enough, and back again the
// game's own TAA shows from the first frame on that has none for it.
PICTURE_TEST(RunInFrameAtTheLastPassOnlyInHdr) {
	LastPassGame      g;
	const std::string only = std::string(Control::UpscalerName(UpscalerKind::Game)) + ": It works only with HDR in this game";
	g.hdr                  = false;
	for (int i = 0; i < 20; i++) {
		const auto out = g.Take();
		CHECK(!out.taken && out.table == 0 && !out.at_taa.skip_dispatch);
		g.Marks(out);
	}
	CHECK(g.upscaler.starts == 0 && g.Session().Off() && RowOfUpscaler(g.run).starts_with(only));
	CHECK(!g.run.frames.StageFacts().upscaler_ahead);
	g.hdr = true;
	CHECK(g.Runs());
	g.Marks(g.Take());
	CHECK(RowOfUpscaler(g.run).empty());
	g.hdr = false;
	for (int i = 0; i < 20; i++) {
		const auto out = g.Take();
		CHECK(out.at_draw.call == nullptr && out.table == 0 && (i == 0 || !out.at_taa.skip_dispatch));
		g.Marks(out);
	}
	CHECK(RowOfUpscaler(g.run).starts_with(only));
}

// Frame generation gets the frame's depth and motion beside the call, each frame following the other.
PICTURE_TEST(RunInFrameAtTheLastPassBesideFrameGen) {
	LastPassGame g;
	CHECK(g.Runs());
	g.run.changes.SetFrameGen(FrameGenMode::Fsr3);
	CHECK(g.Until([&] { return g.run.guides.Stage().Runs(); }));
	g.Marks(g.Take());
	uint64_t after = 0;
	for (int i = 0; i < 4; i++) {
		const auto out = g.Take();
		CHECK(out.at_draw.call != nullptr && out.at_draw.gate == 0 && !out.at_draw.before.empty() && !out.at_draw.call->instead.empty() && out.table != 0);
		g.Marks(out);
		FrameGen::GuideFrame got;
		bool                 there = false;
		CHECK(Soon([&] { return there = there || g.run.guides.Take(after, out.at_draw.id, &got, out.at_draw.id); }) && got.seq == out.at_draw.id);
		CHECK(after == 0 || (got.seq == after + 1 && !got.reset));
		after = got.seq;
		g.run.guides.Release(got.set);
	}
}

// An upscaler waits for memory, and there is enough for frame generation, which runs beside it: on each of the three ways every frame gives it depth and motion, one
// following the other, as with the game's own upscaler chosen. So it does where the upscaler was lost in play, and where both have waited from the start.
template <AnyRoute::Way way, bool lost>
static void GuidesBesideAWaitingUpscaler() {
	using Upscale::Phase;
	auto&    run     = AnyRoute::New(way);
	auto&    session = run.upscaler.Session();
	auto&    stage   = run.guides.Stage();
	AnyRoute game {.way = way, .run = run};
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	FakeBoard::g_server.there = true;
	if (lost) {
		CHECK(game.Until([&] { return session.Running(); }));
		CHECK(session.GiveWay(session.Now().generation));
	}
	MemoryIs({.available = Memory::Pressure::kGoneMiB - 1}); // (frame generation may have started beside the upscaler by now: it goes too)
	CHECK(game.Until([&] { return session.Now().phase == Phase::Waiting && !stage.Holds(); }));
	CHECK(!run.frames.StageFacts().upscaler_ahead);
	MemoryIs({.available = 100}); // not gone any more, and still too little for either
	CHECK(!game.Until([&] { return session.Now().phase != Phase::Waiting || stage.Holds(); }, 700));
	// Enough for frame generation, and too little for the upscaler.
	const long need = run.upscaler.NeedMiB(UpscalerKind::Fsr3, way == AnyRoute::Way::Packets ? 1080 : 1440, 2160), cost = stage.CostMiB(run.guides.Chosen());
	CHECK(need > cost + 128);
	MemoryIs({.available = cost + 128 + Memory::kKeepMiB});
	CHECK(game.Until([&] { return stage.Runs() && session.Now().phase == Phase::Waiting; }));
	game.Frame();
	game.guides = game.resets = game.follows = 0;
	for (int i = 0; i < 50; i++) game.Frame();
	CHECK(stage.Runs() && session.Now().phase == Phase::Waiting);
	CHECK(game.guides == 50 && game.resets == 0 && game.follows == 50);
	run.changes.SetFrameGen(FrameGenMode::Off);
	Leaves(run);
	CHECK(FakeBoard::g_images == 0);
	g_pssr = false;
}
PICTURE_TEST(RunGuidesBesideAWaitingUpscaler) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::InPlace, true>(); }
PICTURE_TEST(RunGuidesBesideOneThatWaitsFromTheStart) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::InPlace, false>(); }
PICTURE_TEST(RunGuidesBesideAWaitingUpscalerAtTheLastPass) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::LastPass, true>(); }
PICTURE_TEST(RunGuidesBesideOneThatWaitsFromTheStartAtTheLastPass) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::LastPass, false>(); }
PICTURE_TEST(RunGuidesBesideAWaitingUpscalerWithPackets) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::Packets, true>(); }
PICTURE_TEST(RunGuidesBesideOneThatWaitsFromTheStartWithPackets) { GuidesBesideAWaitingUpscaler<AnyRoute::Way::Packets, false>(); }

// A game whose motion image is of a kind that the programs do not take: no generator is ever made, so none says it. The player reads it all the same, and no word of it
// for frames that have none, as in a menu.
PICTURE_TEST(RunGuidesOfAnotherKind) {
	using FrameGen::Why;
	auto&      run   = AnyRoute::New(AnyRoute::Way::InPlace);
	auto&      stage = run.guides.Stage();
	AnyRoute   game {.way = AnyRoute::Way::InPlace, .run = run};
	const auto why = [&] { return stage.Now().why == Why::Frames ? stage.Told() : FrameGen::Trouble::None; };
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	CHECK(game.Until([&] { return stage.Runs(); }));
	game.change = [](Adapters::CapturedFrame& s) { s.res[Adapters::kMotion].present = false; };
	game.guides = 0;
	(void)game.Until([&] { return why() != FrameGen::Trouble::None; }, 4000);
	CHECK(game.guides == 0 && why() == FrameGen::Trouble::None && stage.Runs());
	game.change = [](Adapters::CapturedFrame& s) { s.res[Adapters::kMotion].t = Gpu::LinearTexture(0x4300000000ull, 2560, 1440, 65); }; // 32_32_FLOAT
	CHECK(game.Until([&] { return why() != FrameGen::Trouble::None; }));
	CHECK(game.guides == 0 && stage.Runs() && Control::FrameGenShortfalls(stage.Now(), "FG", stage.Told()).waits->why.code == Control::Because::GameGuides);
	game.change = {}; // and it is over with the first frames that can be read
	CHECK(game.Until([&] { return stage.Now().why == Why::None; }) && game.guides > 0);
	run.changes.SetFrameGen(FrameGenMode::Off);
	Leaves(run);
}

// Without the guard nobody looks for room, so a packet's upscaler that its server has refused for memory does not wait: neither the log nor the row says that it does.
PICTURE_TEST(RunPacketsWithoutTheGuard) {
	g_pssr = true;
	auto& run     = NewRun(WithPackets("fsr3", "0"));
	auto& session = run.upscaler.Session();
	Packets game {.run = run};
	FakeBoard::g_server.there        = true;
	FakeBoard::g_server.trial_status = Upscale::Wire::kStatusNoRoom;
	run.frames.Prepare();
	run.frames.StartWorker();
	CHECK(game.Until([&] { return session.Now().no_room && !Upscale::IsUp(session.Now()) && session.Now().phase != Upscale::Phase::Starting; }));
	game.Send();
	CHECK(game.Reason() == "unavailable" && session.Now().phase == Upscale::Phase::Failed);
	CHECK(RowOfUpscaler(run) == std::string(Control::kPlainScaling) + ": " + Control::WhyText({Control::Because::NoMemory}));
	FakeBoard::g_server.trial_status = 0;
	Leaves(run);
	g_pssr = false;
}

// The menu says of an upscaler what a start would say, and of frame generation whether it would wait: whatever memory there is, with nothing running and beside both of
// them. It reads no file for that; a thread does, as long as the menu asks.
PICTURE_TEST(RunMenuJudgesAsTheStart) {
	// The menu of a test before looks once a second, for three more after it was asked last.
	int before_us = -1;
	for (int i = 0; i < 10 && before_us != g_looks; i++) {
		before_us = g_looks;
		std::this_thread::sleep_for(std::chrono::milliseconds(1300));
	}
	CHECK(before_us == g_looks);
	const Env k1440 = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"},
	                   {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}};
	auto&     run   = NewRun(k1440, "PPSA01341");
	static auto& room = *new Run::MenuRoom(run.title, run.choices, run.guides, run.upscaler, {.every = 0.02, .asked = 0.3, .old = 1}); // (never freed, as the run: its thread)
	CHECK(room.Now().budget_mib < 0); // (nobody has read it yet)
	CHECK(Soon([&] { return room.Now().budget_mib == static_cast<int>(kPlenty.available - Memory::kKeepMiB); }));
	run.choices.OutputIs(TaaFrame().n.output);
	run.upscaler.GameMemory().SetRanges({{0x7000000000ull, 0x7000000000ull + (253ull << 20u)}});

	Control::TitleCaps caps;
	caps.profile = caps.fg_guides = true;
	const auto options = [&](const Control::ImageSettings& want) { // as the menu asks for them, by the figures that are there once it has looked again
		caps.pass_output_h = run.choices.PassLines();
		for (int m = 0; m < static_cast<int>(FrameGenMode::Count); m++) {
			caps.framegen_mib[static_cast<size_t>(m)] = static_cast<int>(run.guides.Stage().CostMiB(run.guides.ChoiceOf(static_cast<FrameGenMode>(m))));
		}
		const auto before = std::chrono::steady_clock::now();
		while (std::chrono::steady_clock::now() - before < std::chrono::milliseconds(100)) {
			(void)room.Now();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return Control::Resolve(caps, want, {}, room.Now());
	};
	const auto same = [&](long available, const Control::ImageSettings& want) {
		MemoryIs({.available = available});
		const auto plan = options(want);
		int        waits = 0;
		for (int u = 1; u < static_cast<int>(Upscale::kInTheRow); u++) {
			const auto up   = static_cast<UpscalerKind>(u);
			if (Upscale::Of(up).server == Upscale::Server::InFrame) continue; // (off without room: control/imageOptionsTests.cpp)
			const long back = run.upscaler.GameMemory().MiB() + run.guides.Stage().HeldMiB() + run.upscaler.HoldsMiB();
			const bool fits = run.upscaler.RoomFor(up, 1440, run.choices.LinesWith({.upscaler = up}), back) == Memory::Room::Fits;
			const auto& o   = plan.Row(Control::RowKey::Upscaler).options[static_cast<size_t>(u)];
			CHECK(o.memory.empty() == (fits || (Upscale::IsUp(run.upscaler.Session().Now()) && up == run.choices.Now().upscaler)));
			CHECK(o.ok && o.when == Control::When::Apply && (o.memory.empty() || o.memory[0].starts_with("memory_waits:+")));
			waits += o.memory.empty() ? 0 : 1;
		}
		return waits;
	};
	Control::ImageSettings want;
	want.render_h = 1440;
	// 224 MiB of the game's own upscaler go to one of Kyty's. FSR 3.1 asks for 334, HLX FSR 4 (Lite, and Full as Lite) for 477, HLX DLSS for 545.
	CHECK(same(6000, want) == 0);
	const long own = run.upscaler.GameMemory().MiB();
	CHECK(own > 0 && same(545 - own + 64, want) == 0 && same(545 - own + 63, want) == 1);
	CHECK(same(477 - own + 63, want) == 3 && same(334 - own + 63, want) == 4);

	// Beside one that runs, whose memory comes back for the next: that one stays.
	MemoryIs(kPlenty);
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }) && run.upscaler.GameMemory().Away());
	want.upscaler = UpscalerKind::Fsr3;
	const long holds = run.upscaler.HoldsMiB();
	CHECK(holds == 334 && same(64 + 545 - holds, want) == 0 && same(64 + 477 - holds, want) == 1 && same(64 + 476 - holds, want) == 3);
	// Frame generation has to find room beside it, and what it has itself counts for its other mode. With the game's own upscaler that takes its memory back.
	const auto dynamic = [&](long available, UpscalerKind up) {
		MemoryIs({.available = available});
		auto with     = want;
		with.upscaler = up;
		const auto o  = options(with).Row(Control::RowKey::FrameGen).options[static_cast<size_t>(FrameGenMode::Fsr3Dynamic)];
		CHECK(o.ok && o.when == Control::When::Apply && (o.memory.empty() || o.memory[0].starts_with("memory_waits:+"))); // (without room it can be chosen all the same)
		return o.memory.empty();
	};
	(void)run.guides.Stage().GuidesFor({2560, 1440}); // (a frame says how large they are)
	const long need = run.guides.Stage().CostMiB(run.guides.ChoiceOf(FrameGenMode::Fsr3Dynamic));
	CHECK(need > 0 && dynamic(64 + need, UpscalerKind::Fsr3) && !dynamic(63 + need, UpscalerKind::Fsr3));
	const long lent = run.upscaler.GameMemory().WholeMiB();
	CHECK(lent == 224 && dynamic(64 + need + lent - holds, UpscalerKind::Game) && !dynamic(63 + need + lent - holds, UpscalerKind::Game));

	// Nobody asks: nobody reads. (g_looks counts every reader's: the watch over the running upscaler is one, so that goes first.)
	run.upscaler.AskStop();
	CHECK(Soon([&] { return run.upscaler.Session().Now().phase == Upscale::Phase::Off; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	const int looks = g_looks;
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(g_looks == looks);
	const uint32_t changes = room.Changes();
	std::this_thread::sleep_for(std::chrono::milliseconds(1000)); // (the figures are old now)
	CHECK(room.Now().budget_mib < 0 && Soon([&] { return room.Changes() != changes; }) && room.Now().budget_mib >= 0);

	auto& unguarded = NewRun({{"KYTY_HLX_MEMORY_GUARD", "0"}}); // (a start is refused nothing then)
	(void)unguarded.menu_room.Now();
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	CHECK(unguarded.menu_room.Now().budget_mib < 0);
}

// Frame generation that is chosen while there is no room for it: the choice stands, so that the menu file gets it for the next start, and it starts by itself.
PICTURE_TEST(RunFrameGenWaitsForRoom) {
	auto& run   = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""}}, "PPSA01341");
	auto& stage = run.guides.Stage();
	Proves(run);
	MemoryIs({.available = Memory::kKeepMiB + 100});
	run.changes.SetFrameGen(FrameGenMode::Fsr3);
	const auto runs = [&] { (void)stage.GuidesFor({3840, 2160}); return stage.Runs(); };
	CHECK(Soon([&] { (void)runs(); return stage.Now().why == FrameGen::Why::Memory; }));
	for (int i = 0; i < 30; i++) {
		CHECK(!runs());
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	CHECK(run.choices.Now().framegen == FrameGenMode::Fsr3 && Control::FrameGenWaitsFor(stage.Now()) != Control::Because::None);
	MemoryIs(kPlenty);
	CHECK(Soon(runs, 20000));
	run.changes.SetFrameGen(FrameGenMode::Off);
}

namespace {
// The menu over a run: its rows, and what applies them (gameMenu.cpp, ApplyStaged).
struct Menu {
	Run::GameRun&      run;
	Control::TitleCaps caps {};
	Run::MenuRoom&     room = Room(run);

	static Run::MenuRoom& Room(Run::GameRun& run) { // (never freed, as the run: its thread)
		static auto& rooms = *new std::vector<Run::MenuRoom*>;
		return *rooms.emplace_back(new Run::MenuRoom(run.title, run.choices, run.guides, run.upscaler, {.every = 0.002, .asked = 0.5, .old = 1}));
	}

	[[nodiscard]] Control::Plan Rows(const Control::ImageSettings& want, bool staged = false) const {
		return Control::Resolve(caps, want, {}, room.Now(staged ? &want : nullptr));
	}
	[[nodiscard]] std::vector<std::string> Says(const Control::ImageSettings& want, bool staged = false) const { // of the upscaler chosen
		const auto o = Rows(want, staged).Row(Control::RowKey::Upscaler).options[static_cast<size_t>(want.upscaler)];
		CHECK(o.ok && o.when == Control::When::Apply);
		return o.memory;
	}
	void MemoryIs(long mib) const { // for Kyty's additions; and the menu has seen it
		::MemoryIs({.available = mib + Memory::kKeepMiB - run.upscaler.GameMemory().MiB() - run.upscaler.HoldsMiB()});
		CHECK(Soon([&] { return room.Now().budget_mib == mib; }));
	}
	[[nodiscard]] Control::RowSetters Sets() const {
		return {.render   = [this](const RenderResolution::Choice& c) { run.changes.SetRenderSize(c, true); }, // (RrLive)
		        .upscaler = [this](UpscalerKind u) { run.changes.Apply({.upscaler = u}); },
		        .framegen = [this](FrameGenMode m) { run.changes.SetFrameGen(m); },
		        .variant  = [](Control::MakoVariant::Kind) {},
		        .output   = [this](int h) { run.changes.Apply({.output_h = h}); }};
	}
};
Control::TitleCaps Caps(Control::Backend backend, const std::vector<int>& render_heights, const std::vector<int>& outputs = {}) {
	Control::TitleCaps c;
	c.backend        = backend;
	c.profile        = true;
	c.backend_live   = backend != Control::Backend::None;
	c.render_heights = render_heights;
	c.outputs_kyty   = outputs;
	return c;
}
Adapters::CapturedFrame FullFrame() { // of a title whose images are for the largest size it may go to
	auto s = TaaFrame();
	s.res[Adapters::kReactive] = s.res[Adapters::kComposition] = {.t = Gpu::LinearTexture(0x4000000000ull, 3840, 2160, 1 /* R8 */), .present = true};
	for (auto& r: s.res) {
		if (r.present) r.t = Gpu::LinearTexture(0x4000000000ull, 3840, 2160, static_cast<uint32_t>(r.t.Format()));
	}
	s.n.render = s.n.output = {3840, 2160};
	return s;
}
Env MappedTable(const char* preset) {
	return {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA26344-02.002.000-0c5377bb5fa7.json"},
	        {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", preset}, {"KYTY_HLX_HOME", "/nonexistent"}};
}
} // namespace

// What the menu says before Apply is what becomes of it: each upscaler with each render size staged beside it, whatever memory there is. The title's table of sizes is
// mapped, with a size of its default and without one. Nothing is refused: what has no room is chosen, and waits.
PICTURE_TEST(RunMenuSaysWhatBecomesOfIt) {
	using Kind = RenderResolution::Kind;
	int waits = 0, starts = 0;
	for (const char* preset: {"", "quality"}) {
		auto&      run     = NewRun(MappedTable(preset), "PPSA26344");
		auto&      session = run.upscaler.Session();
		const Menu menu {.run = run, .caps = Caps(Control::Backend::Table, {2160, 1800, 1440, 1080})};
		run.title.RunsCode(Run::Title::Code::Profiled); // (its FSR 3 has run)
		run.upscaler.GameMemory().SetRanges({{0x7000000000ull, 0x7000000000ull + (253ull << 20u)}});
		run.frames.StartWorker();
		CHECK(menu.room.Now().now.render_h == (preset[0] != '\0' ? 1440 : 2160)); // (the size that is in use, whatever the row is called)
		for (const int available: {349, 443, 599, 680}) { // (FSR 3.1 asks for 350, 444 and 706 from 1080, 1440 and 2160 lines, HLX FSR 4 for 571, 600 and 677)
			for (const int height: preset[0] != '\0' ? std::vector<int> {-1, 0} : std::vector<int> {-1, 0, 1440, 1080}) { // (-1: that row is not touched)
				for (const auto up: {UpscalerKind::Fsr3, UpscalerKind::Hlx}) {
					menu.MemoryIs(available);
					const auto                   had = run.choices.Now();
					const Control::ImageSettings want {.render = {height > 0 ? Kind::Fixed : Kind::Game, std::max(height, 0)}, .render_h = std::max(height, 0), .upscaler = up};
					const bool                   says = !menu.Says(want, height >= 0).empty();
					Control::Apply({.up = true, .rr = height >= 0, .upscaler = up, .render = want.render}, menu.Sets());
					CHECK(!run.changes.Refused() && run.choices.Now().upscaler == up);
					FakeBoard::g_server.there = true;
					CHECK(run.upscaler.Ask(FullFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
					CHECK(Soon([&] { return session.Now().phase != Upscale::Phase::Starting; }));
					CHECK((session.Now().phase == Upscale::Phase::Waiting) == says); // (HLX FSR 4 has no files here: it fails for that where there is room)
					(says ? waits : starts)++;
					Control::Revert({.up = true, .rr = height >= 0, .upscaler = UpscalerKind::Game, .render = {had.row, had.row_value}}, menu.Sets());
					CHECK(run.choices.Now().upscaler == UpscalerKind::Game && (height < 0 || preset[0] != '\0' || run.choices.Now().level == had.level));
					CHECK(Soon([&] { return !Upscale::IsUp(session.Now()); }));
				}
			}
		}
	}
	CHECK(waits > 10 && starts > 10);
}

// Both rows staged, whichever came first, over a menu that stays open while the game takes memory: the text follows, and Apply does what it said last.
PICTURE_TEST(RunMenuFollowsTheMemory) {
	using Kind = RenderResolution::Kind;
	auto&      run = NewRun(MappedTable(""), "PPSA26344");
	const Menu menu {.run = run, .caps = Caps(Control::Backend::Table, {2160, 1440})};
	run.title.RunsCode(Run::Title::Code::Profiled);
	run.upscaler.GameMemory().SetRanges({{0x7000000000ull, 0x7000000000ull + (253ull << 20u)}});
	const Control::ImageSettings upscaler {.upscaler = UpscalerKind::Fsr3}, size {.render = {Kind::Fixed, 1440}, .render_h = 1440};
	auto                         both = size;
	both.upscaler                     = UpscalerKind::Fsr3;
	const std::vector<std::string> alone {"memory_waits:+206", "memory_fits:render=1440"};
	menu.MemoryIs(500);
	CHECK(menu.Says(upscaler) == alone && menu.Says(both, true).empty()); // the upscaler first (706), then the size (444)
	CHECK(menu.Says(size, true).empty() && menu.Says(both, true).empty()); // the size first
	const auto changes = menu.room.Changes();
	menu.MemoryIs(400);
	CHECK(menu.room.Changes() != changes && menu.Says(both, true) == std::vector<std::string> {"memory_waits:+44"});
	run.changes.SetFrameGen(FrameGenMode::Off);
	menu.MemoryIs(444);
	CHECK(menu.Says(both, true).empty());

	FakeBoard::g_server.there = true;
	run.frames.StartWorker();
	Control::Apply({.up = true, .rr = true, .upscaler = UpscalerKind::Fsr3, .render = size.render}, menu.Sets());
	CHECK(Titles::LevelSize(run.choices.Now().level).h == 1440);
	CHECK(run.upscaler.Ask(FullFrame(), {.chosen = true, .checked = true, .run = run.upscaler.Session().Now()}) == Adapters::Admission::Starts);
	CHECK(Soon([&] { return run.upscaler.Session().Running(); }) && run.upscaler.HoldsMiB() == 444);
	Control::Revert({.up = true, .rr = true, .upscaler = UpscalerKind::Game, .render = {Kind::Game, 0}}, menu.Sets());
	CHECK(run.choices.Now().upscaler == UpscalerKind::Game && run.choices.Now().level == Titles::kNoLevel);
	CHECK(Soon([&] { return !Upscale::IsUp(run.upscaler.Session().Now()); }));
}

// Another render size or another output while an upscaler of Kyty's runs: it stops, and starts again laid out for it. What is chosen already stops nothing.
PICTURE_TEST(RunSizesChangeInPlay) {
	using Kind    = RenderResolution::Kind;
	auto&      run     = NewRun(MappedTable(""), "PPSA26344");
	auto&      session = run.upscaler.Session();
	const Menu menu {.run = run, .caps = Caps(Control::Backend::Table, {2160, 1440, 1080}, {1440, 1080})};
	run.title.RunsCode(Run::Title::Code::Profiled);
	FakeBoard::g_server.there = true;
	run.frames.StartWorker();
	const auto starts = [&] {
		menu.MemoryIs(4000);
		CHECK(run.upscaler.Ask(FullFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
		CHECK(Soon([&] { return session.Running(); }));
	};
	const auto lines = [&] { return static_cast<int>(Titles::LevelSize(run.choices.Now().level).h); };
	Control::Apply({.up = true, .rr = true, .upscaler = UpscalerKind::Fsr3, .render = {Kind::Fixed, 1440}}, menu.Sets());
	starts(); // (each start waits 5 s for the images of the game's own FSR 3, which nobody locates here)
	CHECK(lines() == 1440);
	Control::Apply({.rr = true, .render = {Kind::Fixed, 1080}}, menu.Sets());
	CHECK(lines() == 1080 && Soon([&] { return session.Off(); }));
	starts();
	Control::Apply({.out = true, .output = 1440}, menu.Sets());
	CHECK(run.choices.Now().output_h == 1440 && lines() == 1080 && Soon([&] { return session.Off(); }));
	starts();
	CHECK(run.upscaler.Images().region[Adapters::kOutput].h == 1440);
	Control::Apply({.rr = true, .out = true, .render = {Kind::Fixed, 1080}, .output = 1440}, menu.Sets());
	CHECK(!Upscale::StopAhead(session.Now()) && session.Running());

	// A share of the mode's best size. While that is not known it is looked for, and all else stays; then it is a size like another.
	run.changes.SetRenderSize({Kind::Scale, 50}, true);
	CHECK(run.title.Table().Finding() && lines() == 1080 && session.Running());
	std::array<uint32_t, 32> sizes {};
	int32_t                  held = -1, entry = 0;
	uint32_t                 now[2] {3840, 2160};
	for (int i = 0; i < 50 && run.title.Table().Finding(); i++) {
		run.title.Table().Frame({.sizes = sizes.data(), .held = &held, .now = now, .entry = &entry}, run.choices.Now().level, Titles::kFullOutput, [&](const auto&) { return run.choices.Now().level; });
	}
	CHECK(run.title.Table().BestLevel() == 0);
	run.changes.SetRenderSize({Kind::Fixed, 1440}, true);
	CHECK(Soon([&] { return session.Off(); }));
	starts();
	run.changes.SetRenderSize({Kind::Scale, 50}, true); // (its mode may be another one by now: looked for at each choice. What is found: PictureGoldenTests, fsr3_scale_in_play)
	CHECK(run.title.Table().Finding() && lines() == 1440 && session.Running());
	Leaves(run);
	CHECK(Soon([&] { return session.Off(); })); // (while it runs its memory is watched: the next test counts who looks)
}

// The render sizes in the game's table of modes are written anew in play: the upscaler starts again for the one that is on. The game's own size is none of them, and
// neither is a size without a level: then it works in the TAA's place.
PICTURE_TEST(RunFollowsWhatIsWritten) {
	const Env env = {{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                 {"KYTY_UPSCALE_PRESET", ""}, {"KYTY_UPSCALER_RR_COMPOSITE", "1"}};
	const auto written = [](int first, int second) {
		g_mode_sizes = Run::Emulator::ModeSizes {.levels = {.first = first, .second = second}, .live = true};
	};
	written(15, -1);
	auto&      run     = NewRun(env, "PPSA01341");
	auto&      session = run.upscaler.Session();
	const auto level   = [&] { return run.choices.Now().level; };
	run.changes.FollowModeSizes(); // (nobody has asked for the sizes yet: the first look finds them)
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }) && level() == 15 && run.choices.RowSizesUpscaler() && run.choices.UpscalesAtLastPass());
	run.changes.FollowModeSizes();
	CHECK(session.Running() && !Upscale::StopAhead(session.Now())); // (the same)
	written(20, -1);
	run.changes.FollowModeSizes();
	CHECK(level() == 20 && Soon([&] { return session.Off(); }));
	written(-1, -1);
	run.changes.FollowModeSizes();
	CHECK(level() == Titles::kNoLevel && run.choices.Now().preset == Preset::Dynamic && !run.choices.UpscalesAtLastPass());
	written(15, 10);
	run.changes.FollowModeSizes();
	CHECK(level() == 15 && run.choices.UpscalesAtLastPass() && !run.choices.FollowWritten(15) && !run.choices.FollowWritten(20));
	CHECK(run.choices.FollowWritten(10) && level() == 10 && !run.choices.FollowWritten(10));

	// A frame of one mode comes while sizes are written: whichever is first, the level in use is the one that is followed from.
	for (int i = 0; i < 2000; i++) {
		written(i % 2 != 0 ? 15 : 20, 10);
		std::thread frame([&] { (void)run.choices.FollowWritten(10); });
		run.changes.FollowModeSizes();
		frame.join();
		CHECK(level() == run.title.Written().Now());
	}
	g_mode_sizes.emplace();
	Leaves(run);
	CHECK(Soon([&] { return session.Off(); }));
}

// The game was started with its own upscaler, and the loader sets its render size in play. One of Kyty's that is chosen then works at the game's last pass, at the size
// that is in use, as after a start with it; and follows another one.
PICTURE_TEST(RunChosenInPlayAtALiveSize) {
	const Env own     = {{"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", "performance"}}; // (the preset is a start's with one of Kyty's: not this one's)
	const auto preset = [](const Run::GameRun& run) { return std::pair {run.choices.Now().level, run.choices.Now().preset}; };
	const std::pair games {Titles::kNoLevel, Preset::Dynamic};
	g_live_size       = Size {1280, 720};
	auto&      run    = NewRun(own);
	const Menu menu {.run = run, .caps = Caps(Control::Backend::Live, {1440, 1080, 720})};
	CHECK(preset(run) == games && !run.choices.UpscalesAtLastPass() && run.choices.NoPlaceInFrame().code == Control::Because::None);
	CHECK(menu.room.Now().now.render_h == 720 && menu.room.Now().now.output_h == 2160 && run.choices.PassLines() == 0);
	auto& session = run.upscaler.Session();
	Proves(run);
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }) && run.choices.UpscalesAtLastPass() && preset(run) == std::pair(20, Preset::UltraPerformance));
	CHECK(run.title.FollowsSize() && run.choices.RestartForSize() == 0);
	g_live_size = Size {1920, 1080}; // (stepped to with an output at once: made for both, once)
	run.changes.Apply({.output_h = 1440});
	CHECK(run.choices.Now().level == 15 && run.choices.Now().output_h == 1440 && Soon([&] { return session.Off(); }));
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(preset(run) == games && !run.choices.UpscalesAtLastPass());
	g_live_size = Size {2560, 1440}; // (while the game's own runs: nobody follows, and nothing has to)
	run.changes.Apply({.upscaler = UpscalerKind::Hlx});
	CHECK(run.choices.Now().level == 10 && run.choices.UpscalesAtLastPass());
	run.changes.Apply({.upscaler = UpscalerKind::Game});

	// A share of the game's size that lies between the levels (67 % of 1440 lines) is one like any other, chosen with it or gone to later.
	const auto size = [&] { return Titles::LevelSize(run.choices.Now().level); };
	g_live_size     = Size {1715, 964};
	CHECK(run.choices.NoPlaceInFrame().code == Control::Because::None && menu.room.Now().now.render_h == 964);
	run.changes.Apply({.upscaler = UpscalerKind::Hlx});
	CHECK(size() == Size(1715, 964) && run.choices.Now().preset == Preset::Custom && run.choices.UpscalesAtLastPass() && run.choices.RestartForSize() == 0);
	g_live_size = Size {3840, 2160}; // (nothing to gain there: it waits with the size it had, also when the output changes)
	run.changes.Apply({.output_h = 1800});
	CHECK(size() == Size(1715, 964) && run.choices.UpscalesAtLastPass());
	run.changes.Apply({.upscaler = UpscalerKind::Game});

	// None at all, and 4K: in the TAA's place, as without a size.
	for (const auto& [size, why]: {std::pair(Size {}, Control::Because::NeedsFixed), std::pair(Size {3840, 2160}, Control::Because::NeedsFixed)}) {
		g_live_size = size;
		CHECK(run.choices.NoPlaceInFrame().code == why);
		run.changes.Apply({.upscaler = UpscalerKind::Hlx});
		CHECK(run.choices.Now().level <= 0 && !run.choices.UpscalesAtLastPass() && run.choices.RestartForSize() == 2);
		run.changes.Apply({.upscaler = UpscalerKind::Game});
	}
	Leaves(run);

	// With a plan the start has its size, and it is followed as before. Switched off: neither.
	g_live_size = Size {1280, 720};
	auto& planned = NewRun({});
	planned.changes.Apply({.upscaler = UpscalerKind::Hlx});
	CHECK(preset(planned) == std::pair(10, Preset::Quality) && !planned.title.SizedLive() && planned.title.FollowsSize());
	auto off = own;
	off.emplace_back("KYTY_UPSCALER_LIVE_FOLLOW", "0");
	auto& former = NewRun(off);
	former.changes.Apply({.upscaler = UpscalerKind::Hlx});
	CHECK(preset(former) == games && !former.choices.UpscalesAtLastPass() && former.choices.NoPlaceInFrame().code == Control::Because::NeedsFixed);
	g_live_size = Size {};
}

// Started with one of Kyty's and without a plan (the executable is not the plan's): nobody knows its size at first. Once the loader does, the upscaler goes to it after some
// frames of it, and to another one that is set in play.
PICTURE_TEST(RunFollowsALiveSize) {
	LastPassGame g({{"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}});
	const auto   level = [&] { return g.run.choices.Now().level; };
	CHECK(level() == Titles::kNoLevel && !g.run.choices.UpscalesAtLastPass());
	g_live_size = Size {2560, 1440};
	CHECK(level() == Titles::kNoLevel && g.run.choices.UpscalesAtLastPass() && !g.Take().taken && !g.run.upscaler.Session().Running());
	CHECK(g.Runs() && level() == 10 && g.Take().taken);
	g_live_size = Size {1920, 1080};
	CHECK(g.Until([&] { return g.Take().taken; }) && level() == 10); // (asked for, and the game is not there yet)
	g.change = [](Adapters::CapturedFrame& s) {
		s.n.render = s.n.output   = {1920, 1080};
		s.res[Adapters::kOutput].t = Gpu::LinearTexture(0x4000000000ull + Adapters::kOutput * 0x10000000ull, 1920, 1080, Gpu::kRgba16f);
	};
	CHECK(!g.Take().taken && level() == 10);
	g_live_size = Size {};
	for (int i = 0; i < 40; i++) g.Marks(g.Take());
	CHECK(level() == 10); // (nobody sets it: the game's own business)
	g_live_size = Size {1920, 1080};
	CHECK(g.Until([&] { return level() == 15; }));
	// Between the levels: only a size that was asked for.
	g.change = [](Adapters::CapturedFrame& s) {
		s.n.render = s.n.output   = {1699, 956};
		s.res[Adapters::kOutput].t = Gpu::LinearTexture(0x4000000000ull + Adapters::kOutput * 0x10000000ull, 1699, 956, Gpu::kRgba16f);
	};
	for (int i = 0; i < 40; i++) g.Marks(g.Take());
	CHECK(level() == 15);
	g_live_size = Size {1699, 956};
	CHECK(g.Until([&] { return Titles::LevelSize(level()) == Size(1699, 956); }));
	g_live_size = Size {};
}
// A start with a render preset, whose size the loader changes to the one asked for before the game's first picture: the upscaler goes there, with the switch only.
PICTURE_TEST(RunFollowsFromAPresetToAnySize) {
	for (const bool on: {true, false}) {
		LastPassGame g({{"KYTY_UPSCALER_ANY_SIZE", on ? "" : "0"}});
		const auto   size = [&] { return Titles::LevelSize(g.run.choices.Now().level); };
		const Size   preset = size();
		CHECK(preset.h != 0 && g.run.title.Plan().applied);
		g_live_size = Size {1715, 964};
		g.change    = [](Adapters::CapturedFrame& s) {
			s.n.render = s.n.output   = {1715, 964};
			s.res[Adapters::kOutput].t = Gpu::LinearTexture(0x4000000000ull + Adapters::kOutput * 0x10000000ull, 1715, 964, Gpu::kRgba16f);
		};
		if (on) {
			CHECK(g.Until([&] { return size() == Size(1715, 964); }) && g.run.choices.UpscalesAtLastPass());
		} else {
			for (int i = 0; i < 40; i++) g.Marks(g.Take());
			CHECK(size() == preset);
		}
		g_live_size = Size {};
	}
}

// The player picks another upscaler while one runs, and there is no room for it: it is chosen and waits, without a dialog. The former one has gone for it; it would fit,
// and is not started again, unless he goes back to it. Once there is room the one he has picked starts by itself.
PICTURE_TEST(RunPickedWithoutRoomWaits) {
	Helper     helper;
	auto&      run     = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"}, {"KYTY_RENDER_PRESET_PATCH", ""},
	                             {"KYTY_HLX_SOCKET", helper.path}}, "PPSA01341");
	auto&      session = run.upscaler.Session();
	const Menu menu {.run = run, .caps = Caps(Control::Backend::None, {})};
	const auto asks    = [&] { return run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}); };
	const auto row     = [] {
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler") return f;
		}
		return Control::Fallback {};
	};
	const Control::ImageSettings dlss {.upscaler = UpscalerKind::HlxDlss};
	Proves(run);
	run.choices.OutputIs(TaaFrame().n.output); // (what a frame of the TAA says; to 1440 lines FSR 3.1 takes 334, DLSS 545)
	for (const bool back: {true, false}) {
		Starts(run);
		CHECK(Soon([&] { return session.Running(); }));
		menu.MemoryIs(500);
		CHECK(menu.Says(dlss) == std::vector<std::string>({"memory_waits:+45", "memory_instead:upscaler=fsr3"}));
		run.changes.Apply({.upscaler = UpscalerKind::HlxDlss});
		CHECK(!run.changes.Refused() && run.choices.Now().upscaler == UpscalerKind::HlxDlss);
		CHECK(Soon([&] { return session.Off(); }));
		MemoryIs({.available = 500 + Memory::kKeepMiB}); // (what the former one had is back)
		const int started = FakeBoard::g_server.started;
		CHECK(asks() == Adapters::Admission::Starts && Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }));
		CHECK(RowOfUpscaler(run) == "Game: " + kWaits && row().asked == Control::UpscalerName(UpscalerKind::HlxDlss) && !Control::FallbackLasting(row()));
		CHECK(Soon([&] { return menu.Says(dlss) == std::vector<std::string> {"memory_waits:+45"}; }));
		for (int i = 0; i < 20; i++) {
			CHECK(asks() != Adapters::Admission::Starts);
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		CHECK(FakeBoard::g_server.started == started && run.choices.Now().upscaler == UpscalerKind::HlxDlss);
		if (!back) break;
		Starts(run);
		CHECK(Soon([&] { return session.Running(); }) && session.Now().kind == UpscalerKind::Fsr3 && RowOfUpscaler(run).empty()); // (at once: it fits)
		run.upscaler.AskStop();
		CHECK(Soon([&] { return session.Off(); }));
	}
	MemoryIs(kPlenty);
	CHECK(Soon([&] { return session.Off(); }, 14000));
	helper.Serves();
	CHECK(asks() == Adapters::Admission::Starts && Soon([&] { return session.Running(); }) && session.Now().kind == UpscalerKind::HlxDlss && RowOfUpscaler(run).empty());
	run.changes.Apply({.upscaler = UpscalerKind::Game});
	CHECK(Soon([&] { return session.Off(); }));
}

// A larger size that is stepped to while an upscaler runs, for which there is no room: it can be chosen, the row says before that the upscaler will wait, and so it does.
PICTURE_TEST(RunMenuOfALargerSize) {
	// A render size that the upscaler follows.
	auto&      run = NewRun({{"KYTY_UPSCALE_PRESET", "performance"}, {"KYTY_RENDER_PRESET_PATCH", std::string(KYTY_TITLE_PROFILES) + "/PPSA38500-01.002.001-render-performance.json"}});
	const Menu menu {.run = run, .caps = Caps(Control::Backend::Live, {2160, 1440, 1080})};
	CHECK(run.title.FollowsSize() && menu.room.Now().now.render_h == 1080);
	auto& session = run.upscaler.Session();
	Starts(run);
	CHECK(Soon([&] { return session.Running(); }) && run.upscaler.HoldsMiB() == 350);
	menu.MemoryIs(400);
	const Control::ImageSettings larger {.render = {RenderResolution::Kind::Fixed, 1440}, .render_h = 1440, .upscaler = UpscalerKind::Fsr3};
	CHECK(menu.Says(larger).empty() && menu.Says(larger, true) == std::vector<std::string>({"memory_waits:+44", "memory_fits:render=1080"}));
	MemoryIs({.available = 400 + Memory::kKeepMiB});
	run.choices.RenderAt(Titles::LevelOfSize({2560, 1440})); // (the game goes there: Frames::FollowRenderSize)
	run.upscaler.AskStop();
	CHECK(Soon([&] { return session.Off(); }));
	CHECK(run.upscaler.Ask(TaaFrame(), {.chosen = true, .checked = true, .run = session.Now()}) == Adapters::Admission::Starts);
	CHECK(Soon([&] { return session.Now().phase == Upscale::Phase::Waiting; }) && run.choices.Now().upscaler == UpscalerKind::Fsr3);
	Leaves(run);

	// An output that the engine takes: 334 at 1440 lines, 444 at 4K.
	auto&      engine = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA01341-01.007.000-d499226cdc4b.json"},
	                            {"KYTY_RENDER_PRESET_PATCH", ""}, {"KYTY_UPSCALE_PRESET", ""}}, "PPSA01341");
	Menu       live {.run = engine, .caps = Caps(Control::Backend::Bounds, {}, {1440})};
	live.caps.output_live = live.caps.output_caps_render = true;
	auto&      its = engine.upscaler.Session();
	engine.choices.OutputIs({2560, 1440});
	Proves(engine);
	Starts(engine);
	CHECK(Soon([&] { return its.Running(); }) && engine.upscaler.HoldsMiB() == 334);
	live.MemoryIs(400);
	const auto at = [&](int output) {
		const auto p = live.Rows({.render_h = 2160, .upscaler = UpscalerKind::Fsr3, .output = output});
		return p.Row(Control::RowKey::Output).options[static_cast<size_t>(Control::OptionIndex(Control::RowKey::Output, ""))];
	};
	CHECK(at(1440).ok && at(1440).memory == std::vector<std::string>({"memory_size:+306", "memory_fits:output=1440"}) && at(0).memory == at(1440).memory);
	MemoryIs({.available = 400 + Memory::kKeepMiB});
	auto frame = TaaFrame(); // the engine writes at 4K now, larger than the images
	frame.res[Adapters::kOutput].t = Gpu::LinearTexture(0x5000000000ull, 3840, 2160, Gpu::kRgba16f);
	frame.n.output                 = {3840, 2160};
	for (int i = 0; i < 100 && its.Running(); i++) engine.upscaler.TooSmallFor({.output = true, .need = {3840, 2160}, .have = {2560, 1440}});
	CHECK(Soon([&] { return its.Off(); }));
	CHECK(engine.upscaler.Ask(frame, {.chosen = true, .checked = true, .run = its.Now()}) == Adapters::Admission::Starts);
	CHECK(Soon([&] { return its.Now().phase == Upscale::Phase::Waiting; }) && RowOfUpscaler(engine) == "Game: " + kWaits);
	Leaves(engine);
}

// The size that a text names makes room: the next start with it runs in the memory that there was, and without it waits.
PICTURE_TEST(RunMenuNamesASizeThatFits) {
	const long enough = 334 + 50; // FSR 3.1 from 1440 lines asks for 444 to 4K, for 334 to 1440
	Menu       menu {.run = NewRun({}), .caps = Caps(Control::Backend::None, {1440}, {1800, 1440})};
	menu.caps.preset_rows = true;
	menu.MemoryIs(enough);
	const Control::ImageSettings want {.render = {RenderResolution::Kind::Fixed, 1440}, .render_h = 1440, .upscaler = UpscalerKind::Fsr3};
	CHECK(menu.Says(want) == std::vector<std::string>({"memory_waits:+60", "memory_fits:output=1440"}));
	for (const char* output: {"1440", "2160"}) {
		auto& then = NewRun({{"KYTY_UPSCALER", "fsr3"}, {"KYTY_UPSCALE_OUTPUT", output}});
		MemoryIs({.available = enough + Memory::kKeepMiB});
		Starts(then);
		CHECK(Soon([&] { return then.upscaler.Session().Running() || then.upscaler.Session().Now().no_room; }));
		CHECK(then.upscaler.Session().Running() == (std::string(output) == "1440"));
		then.upscaler.AskStop();
		CHECK(Soon([&] { return !Upscale::IsUp(then.upscaler.Session().Now()); }));
		Leaves(then);
	}
}

// Whether the TAA is still being measured is a question that makes nothing: before the calibrator is there the answer is yes.
PICTURE_TEST(RunAsksWhetherItIsMeasured) {
	static Run::Late<int> late; // (it is never freed)
	CHECK(late.There() == nullptr && late.Get([] { return 3; }) == 3 && late.There() != nullptr && *late.There() == 3);

	const std::string profile = std::string(KYTY_TITLE_PROFILES) + "/PPSA03671-01.001.005-3f15c99ec93a";
	auto&             run     = NewRun({{"KYTY_UPSCALER_PROFILE", profile + ".json"}}, "PPSA03671");
	CHECK(run.title.Calibrating());
	run.title.ReadCalibration(); // (the shipped one, beside the profile)
	CHECK(!run.title.Calibrating());
	auto& none = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA26344-02.002.000-0c5377bb5fa7.json"}}, "PPSA26344"); // its FSR 3 says all
	CHECK(!none.title.Calibrating());
}

// The Tone curve row does nothing while the game leaves the pass of its table out: the player reads that, after some seconds, and not once he has the game's curve back.
PICTURE_TEST(RunTellsOfAnUnusedToneCurve) {
	static double later;
	later = 0;
	MonoSetSource([] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + later; });
	const auto why = [](Run::GameRun& run) {
		later += 1;
		run.notices.Tick();
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "tone_curve") return f.code;
		}
		return Control::Because::None;
	};
	auto& run = NewRun({{"KYTY_UPSCALER_PROFILE", std::string(KYTY_TITLE_PROFILES) + "/PPSA38500-01.003.001-a8a89fac5b24.json"}}, "PPSA38500");
	CHECK(run.title.Profile().tone);
	for (int i = 0; i < 6; i++) CHECK(why(run) == Control::Because::None);
	run.changes.SetToneCurve(Control::ToneCurve::VanillaPlus);
	for (int i = 0; i < 3; i++) CHECK(why(run) == Control::Because::None);
	for (int i = 0; i < 2; i++) (void)why(run);
	CHECK(why(run) == Control::Because::ToneUnused);
	run.changes.SetToneCurve(Control::ToneCurve::Game);
	CHECK(why(run) == Control::Because::None);
	run.changes.SetToneCurve(Control::ToneCurve::VanillaPlus);
	CHECK(why(run) == Control::Because::None);
	MonoSetSource(nullptr);
}

// Everybody at once, for the thread checker: the menu, its tick on two threads, the translator, the end marks.
PICTURE_TEST(RunAllThreads) {
	auto&                    run  = NewRun({});
	const auto               ends = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
	std::vector<std::thread> threads;
	const uint32_t           out_of_nowhere[16] {}; // (user data)
	const auto               often = [&](const std::function<void(unsigned)>& f) {
        threads.emplace_back([&, f] {
            for (unsigned n = 1; std::chrono::steady_clock::now() < ends; n++) f(n);
        });
	};
	often([&](unsigned n) { run.changes.Apply({.upscaler = n % 3 == 0 ? UpscalerKind::Fsr3 : n % 3 == 1 ? UpscalerKind::Game : UpscalerKind::Hlx}); });
	often([&](unsigned n) {
		run.changes.SetFrameGen(n % 2 == 0 ? FrameGenMode::Fsr3 : FrameGenMode::Off);
		run.changes.SetSharpen(static_cast<int>(n % 11));
		run.changes.SetDespeckle(static_cast<int>(n % 3));
		run.changes.SetToneCurve(n % 2 == 0 ? Control::ToneCurve::VanillaPlus : Control::ToneCurve::Game);
	});
	for (int i = 0; i < 2; i++) {
		often([&](unsigned) {
			run.notices.Tick();
			(void)run.notices.Line();
			(void)run.menu_room.Now();
		});
	}
	often([&](unsigned n) { // RECORD
		run.choices.RenderAt(static_cast<int>(10 + n % 3));
		Run::Boundary                 out;
		std::shared_ptr<Run::Written> written; // one translation, which is thrown away every other time
		(void)run.frames.TakeBoundary(n, 0x1000, n % 2 == 0, &out, Run::WrittenNow(&written));
		run.frames.TaaDispatch({.packet = n, .shader = 0x1000, .ud = out_of_nowhere, .have = 0xffff, .compute_ring = false}, Run::WrittenNow(&written));
		if (written && n % 2 == 0) run.frames.TakeBack(*written);
		run.frames.BufferEnds();
		(void)run.frames.SkipDispatch(n, Run::WrittenNow(&written));
		(void)run.frames.Hooks();
		(void)run.frames.StageFacts();
	});
	often([&](unsigned n) { // MARK
		run.frames.InputsPassed(n, true);
		run.frames.OutputPassed(n, n % 2 == 0);
		run.flips.FramePassed(n);
		run.flips.FlipPassed(static_cast<int>(n % 3));
	});
	for (auto& t: threads) t.join();
	CHECK(run.choices.Now().despeckle >= 0);
}
