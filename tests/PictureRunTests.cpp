// One game's run (src/graphics/picture/run/) with threads: what happens when the menu, the automatic start, the game and the frame worker want something at
// the same time. The run is the real one, made for each test over an emulator of the test's own (run/emulator.h); there is no GPU, no game and no helper
// program, and no upscaler starts. What it does for a frame, word for word, is in picture_golden_tests.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/ledger/missingGuides.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/gameRun.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/sessionState.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"
#include "picture/meanwhile.h"

using namespace Picture;
using Control::FrameGenMode;
using Control::UpscalerKind;
using Titles::Preset;

namespace {
constexpr Memory::SystemMemory kPlenty {6000, 500, 0.0, 5000, 14000}, kNone {100, 0, 0.0, 5000, 14000};
Memory::SystemMemory  g_memory = kPlenty;
std::function<void()> g_meanwhile; // once, as the memory is next read: that is in the middle of a change
std::mutex            g_memory_mutex; // for both
std::atomic<int>      g_sharpen {-1};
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
    .pssr_session        = [] { return Adapters::Pssr::BaseSession {}; },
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
} // namespace

// The player chooses another upscaler; the translator sees at that moment that the game renders at another size, and follows it.
PICTURE_TEST(RunKeepsTheGamesSize) {
	auto& run = NewRun({});
	CHECK(run.choices.Now().preset == Preset::Quality && Titles::LevelSize(run.choices.Now().level).h == 1440);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3});
	Joined();
	const auto now = run.choices.Now();
	CHECK(now.upscaler == UpscalerKind::Fsr3);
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
	auto& run = NewRun({});
	CHECK(run.choices.Now().preset == Preset::Quality);
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3, .render = {{.preset = Preset::Quality, .level = run.choices.LevelOf(Preset::Quality)}}});
	Joined();
	CHECK(run.choices.Now().preset == Preset::Quality && Titles::LevelSize(run.choices.Now().level).h == 1440);
}

// The player asks for a size, which goes before the one that the game was seen at.
PICTURE_TEST(RunTakesThePlayersSize) {
	auto& run = NewRun({});
	Meanwhile([&] { run.choices.RenderAt(Titles::LevelOfSize({1920, 1080})); });
	run.changes.Apply({.upscaler = UpscalerKind::Fsr3, .render = {{.preset = Preset::UltraQuality, .level = run.choices.LevelOf(Preset::UltraQuality)}}});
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
	often([&](unsigned n) { run.changes.Apply({.upscaler = n % 3 == 0 ? UpscalerKind::Fsr3 : n % 3 == 1 ? UpscalerKind::Game : UpscalerKind::Hlx}); });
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
