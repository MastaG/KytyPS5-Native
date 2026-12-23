// One game's run (src/graphics/picture/run/) with threads: what happens when the menu, the automatic start, the game and the frame worker want something at
// the same time. The run is the real one, made for each test over an emulator of the test's own (run/emulator.h); there is no GPU, no game and no helper
// program, and no upscaler starts. What it does for a frame, word for word, is in picture_golden_tests.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <unistd.h>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/generators.h"
#include "graphics/picture/ledger/missingGuides.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/gameRun.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/upscalers.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"

using namespace Picture;
using Control::FrameGenMode;
using Control::FrameGenName;
using Control::UpscalerKind;
using Titles::Preset;

namespace {
constexpr Memory::SystemMemory kPlenty {6000, 500, 0.0, 5000, 14000}, kNone {100, 0, 0.0, 5000, 14000};
Memory::SystemMemory  g_memory = kPlenty;
std::function<void()> g_meanwhile; // once, as the memory is next read: that is in the middle of a change
std::mutex            g_memory_mutex; // for both
std::atomic<int>      g_sharpen {-1};
std::atomic<bool>     g_pssr {false}; // the loader has opened the game's PSSR
} // namespace

// ---- What a run is linked with and this test plays ----
namespace Picture::Memory {
SystemMemory ReadSystemMemory(bool) {
	std::function<void()> meanwhile;
	SystemMemory          now;
	{
		std::lock_guard lock(g_memory_mutex);
		meanwhile = std::exchange(g_meanwhile, nullptr);
		now       = g_memory;
	}
	if (meanwhile) meanwhile();
	return now;
}
long AvailableMiB() { return 0; }
} // namespace Picture::Memory
namespace Picture::Upscale::Fsr31 {
int  Host::Start() { return -1; } // (no server: every start fails)
bool Host::Join(double) { return true; }
void Serve(OwnedFd, const Settings&) {}
} // namespace Picture::Upscale::Fsr31

namespace {
using Env = std::vector<std::pair<const char*, std::string>>;

constexpr Run::Emulator kEmulator {
    .title_id            = [] { return std::string("PPSA38500"); },
    .pro_mode            = [] { return false; },
    .mode_sizes          = [](bool, bool) { return Run::Emulator::ModeSizes {}; },
    .pssr_session        = [] { return Adapters::Pssr::BaseSession {.on = g_pssr.load()}; },
    .pssr_largest_render = [] { return Size {}; },
    .pssr_undecided      = [] { return false; },
    .want_upsampling     = [](bool) {},
    .writes_own_target   = [] { return false; },
    .sharpen_step        = [] { return g_sharpen.load(); },
    .set_sharpen_step    = [](int step, bool) { g_sharpen = step; },
    .mako_variant        = [] { return 0u; },
    .wake_held           = [] {},
    .graphics_waits_for  = [](int) { return false; },
    .lend                = {.give = [](uint64_t, uint64_t) -> uint64_t { return 0; }, .take = [](uint64_t, uint64_t) { return Memory::LentMemory::Ops::Taken {}; }},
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
Run::GameRun& NewRun(const Env& more) {
	static std::vector<std::string> set;
	for (const auto& name: set) unsetenv(name.c_str());
	set.clear();
	const std::string profiles = KYTY_TITLE_PROFILES;
	Env env = {{"KYTY_UPSCALER_PROFILE", profiles + "/PPSA38500-01.002.001-4a8b2d1dc72d.json"},
	           {"KYTY_RENDER_PRESET_PATCH", profiles + "/PPSA38500-render-quality.json"},
	           {"KYTY_UPSCALE_PRESET", "quality"},
	           {"KYTY_UPSCALER_RUNTIME_RESULTS", ""}};
	env.insert(env.end(), more.begin(), more.end());
	for (const auto& [name, value]: env) setenv(name, value.c_str(), 1), set.emplace_back(name);
	PictureTests::FakeKfd::Install();
	g_sharpen = -1;
	MemoryIs(kPlenty);
	static auto& runs = *new std::vector<Run::GameRun*>; // (held, so that a leak checker finds nothing lost)
	auto&        run  = *runs.emplace_back(new Run::GameRun(kEmulator));
	run.title.ReadFiles();
	run.choices.Load();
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
Control::Settings Chosen(Run::GameRun& run, UpscalerKind upscaler) { // as the menu does it
	Control::Settings s = run.choices.Now();
	s.upscaler          = upscaler;
	return s;
}
} // namespace

// The player chooses another upscaler; the translator sees at that moment that the game renders at another size, and follows it.
PICTURE_TEST(RunKeepsTheGamesSize) {
	auto& run = NewRun({});
	CHECK(run.choices.Now().preset == Preset::Quality && Titles::LevelSize(run.choices.Now().level).h == 1440);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply(Chosen(run, UpscalerKind::Fsr3));
	Joined();
	const auto now = run.choices.Now();
	CHECK(now.upscaler == UpscalerKind::Fsr3);
	CHECK(Titles::LevelSize(now.level).h == 1080 && now.preset == Preset::Performance);
}

// The player asks for a size, which goes before the one that the game was seen at.
PICTURE_TEST(RunTakesThePlayersSize) {
	auto& run = NewRun({});
	auto  s   = Chosen(run, UpscalerKind::Fsr3);
	s.preset  = Preset::UltraQuality;
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply(s);
	Joined();
	CHECK(run.choices.Now().preset == Preset::UltraQuality && Titles::LevelSize(run.choices.Now().level).h > 1440);
}

// The automatic start is under way when the player chooses: his choice stands, whoever comes first.
PICTURE_TEST(RunPlayerBeforeTheAutomaticStart) {
	const Env automatic = {{"KYTY_UPSCALER", "auto"}, {"KYTY_UPSCALER_AUTO", "fsr3"}, {"KYTY_FRAMEGEN", "fsr3"}};
	auto&     run       = NewRun(automatic);
	Meanwhile([&] {
		run.changes.Apply(Chosen(run, UpscalerKind::Hlx));
		run.changes.SetFrameGen(FrameGenMode::Off);
	});
	run.changes.InputProven();
	Joined();
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx);
	CHECK(run.choices.Now().framegen == FrameGenMode::Off);

	auto& before = NewRun(automatic);
	before.changes.Apply(Chosen(before, UpscalerKind::Game)); // (the game's own is a choice too)
	before.changes.SetFrameGen(FrameGenMode::Off);
	before.changes.InputProven();
	CHECK(before.choices.Now().upscaler == UpscalerKind::Game && before.choices.Now().framegen == FrameGenMode::Off);

	auto& alone = NewRun(automatic);
	alone.changes.InputProven();
	CHECK(alone.choices.Now().upscaler == UpscalerKind::Fsr3 && alone.choices.Now().framegen == FrameGenMode::Fsr3);
}

// HLX FSR 4 Full is not among the upscaler files, and HLX DLSS is not built yet: the one cannot be chosen, and Lite stands in for it at the start; the other
// can, for it comes at the next start of the game.
PICTURE_TEST(RunWithoutTheLibraries) {
	auto& run = NewRun({{"KYTY_HLX_HOME", "/nonexistent"}, {"KYTY_HLX_PROTON", "/nonexistent"}, {"KYTY_UPSCALER", "hlx_fsr4_full"}});
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx && run.choices.StoodInFor() == UpscalerKind::HlxFull);
	for (int u = 0; u < static_cast<int>(UpscalerKind::Count); u++) {
		const auto kind = static_cast<UpscalerKind>(u);
		CHECK(run.changes.Available(kind) == (Upscale::Of(kind).comes != Upscale::Library::InSomeReleases));
	}
	CHECK(!run.changes.Available(UpscalerKind::HlxFull) && run.changes.Available(UpscalerKind::HlxDlss));
	run.changes.Apply(Chosen(run, UpscalerKind::HlxFull));
	CHECK(run.changes.Refused() && run.changes.Refused()->why == Control::kNotInTheFiles);
	CHECK(run.choices.Now().upscaler == UpscalerKind::Hlx && run.choices.StoodInFor() == UpscalerKind::HlxFull);
	run.changes.Apply(Chosen(run, UpscalerKind::HlxDlss));
	CHECK(!run.changes.Refused() && run.choices.Now().upscaler == UpscalerKind::HlxDlss && run.choices.StoodInFor() == UpscalerKind::Game);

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

// HLX DLSS is not built on this PC yet: the player reads that it comes at the next start, before any packet was tried.
PICTURE_TEST(RunTellsWhatIsNotBuiltYet) {
	const auto told = [](const char* upscaler) {
		auto& run = NewRun({{"KYTY_NATIVE_PSSR", "hlx-hdr"}, {"KYTY_HLX_HOME", "/nonexistent"}, {"KYTY_HLX_PROTON", "/nonexistent"}, {"KYTY_UPSCALER", upscaler}});
		run.notices.Tick();
		for (const auto& f: Control::RunningFallbacks().All()) {
			if (f.row == "upscaler" && f.why.find("at the next game start") != std::string::npos) return f.asked;
		}
		return std::string();
	};
	g_pssr = true;
	CHECK(told("hlx_dlss_e") == Control::UpscalerName(UpscalerKind::HlxDlss) && told("hlx_fsr4").empty());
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
			CHECK(run.guides.WantsLiveFov() == (pssr && m.maker == FrameGen::Maker::Fsr3));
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
	run.changes.Apply(Chosen(run, UpscalerKind::Fsr3));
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

// Everybody at once, for the thread checker: the menu, its tick on two threads, the translator, the end marks.
PICTURE_TEST(RunAllThreads) {
	auto&                    run  = NewRun({});
	const auto               ends = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
	std::vector<std::thread> threads;
	const auto               often = [&](const std::function<void(unsigned)>& f) {
        threads.emplace_back([&, f] {
            for (unsigned n = 1; std::chrono::steady_clock::now() < ends; n++) f(n);
        });
	};
	often([&](unsigned n) { run.changes.Apply(Chosen(run, n % 3 == 0 ? UpscalerKind::Fsr3 : n % 3 == 1 ? UpscalerKind::Game : UpscalerKind::Hlx)); });
	often([&](unsigned n) {
		run.changes.SetFrameGen(n % 2 == 0 ? FrameGenMode::Fsr3 : FrameGenMode::Off);
		run.changes.SetSharpen(static_cast<int>(n % 11));
		run.changes.SetDespeckle(static_cast<int>(n % 3));
	});
	for (int i = 0; i < 2; i++) {
		often([&](unsigned) {
			run.notices.Tick();
			(void)run.notices.Line();
		});
	}
	often([&](unsigned n) { // RECORD
		run.choices.RenderAt(static_cast<int>(10 + n % 3));
		Run::Boundary out;
		(void)run.frames.TakeBoundary(n, 0x1000, n % 2 == 0, &out);
		(void)run.frames.SkipDispatch(n);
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
