#include "graphics/picture/control/turns.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "picture/check.h"

#include <string>

using namespace Picture;
using namespace Picture::Control;

namespace {
// A title's own route with HLX FSR 4 running, and the PSSR route with the same.
UpscalerFacts Running() {
	UpscalerFacts f;
	f.upscaler        = UpscalerKind::Hlx;
	f.runs            = true;
	f.title_supported = f.input_proven = true;
	return f;
}
UpscalerFacts RunsWithPssr() {
	auto f             = Running();
	f.pssr             = true;
	f.packets.upscaled = true;
	f.packets.taken    = 100;
	f.packets.unwritten_ms = 0;
	return f;
}
UpscalerFacts Plain(const char* reason, double seconds) {
	auto f                  = RunsWithPssr();
	f.packets.plain_reason  = reason;
	f.packets.plain_seconds = seconds;
	return f;
}
enum class Lasts { Until, Waits, Starts };
bool Is(const UpscalerFacts& f, const std::string& running, const std::string& why, Lasts lasts = Lasts::Until) {
	const auto a = UpscalerState(f);
	const auto text = WhyText(a.why);
	const auto as   = lasts == Lasts::Until ? FallbackState::Off : why.empty() ? FallbackState::Starting : FallbackState::Paused;
	return a.runs.name == running && text.find(why) != std::string::npos && why.empty() == text.empty() && a.state == as && a.starting == (lasts == Lasts::Starts);
}
bool Is(const UpscalerFacts& f, const std::string& running, Because why, Lasts lasts = Lasts::Until) {
	return UpscalerState(f).why.code == why && Is(f, running, WhyText({why}), lasts);
}
Fallback Told(const Shortfall& s) { return AsFallback("upscaler", s); }
} // namespace

PICTURE_TEST(StatusWithoutAProfile) {
	StartChoices asked;
	const auto   nothing = WithoutProfile(asked, FrameGenMode::Off, Because::NoProfile);
	CHECK(!nothing.upscaler && !nothing.framegen);
	CHECK(nothing.status == "Kyty's upscalers: not for this game");

	asked.upscaler  = UpscalerKind::Fsr3;
	asked.framegen  = FrameGenMode::Fsr3;
	const auto both = WithoutProfile(asked, FrameGenMode::Off, Because::ProfileOfOther);
	CHECK(both.upscaler && both.upscaler->asked == UpscalerName(UpscalerKind::Fsr3) && both.upscaler->runs.name == UpscalerName(UpscalerKind::Game) && both.upscaler->runs.value == "game");
	CHECK(both.upscaler->why.code == Because::ProfileOfOther && both.upscaler->state == FallbackState::Off);
	CHECK(both.framegen && both.framegen->asked == FrameGenName(FrameGenMode::Fsr3) && both.framegen->runs.value == "off");

	asked.framegen = FrameGenMode::Mako; // its program runs without a profile
	CHECK(!WithoutProfile(asked, FrameGenMode::Mako, Because::NoProfile).framegen);
	asked.upscaler  = UpscalerKind::Game;
	asked.automatic = true;
	CHECK(WithoutProfile(asked, FrameGenMode::Mako, Because::NoProfile).upscaler->asked == UpscalerName(UpscalerKind::Hlx));
	asked.automatic   = false;
	asked.hlx_by_mode = true;
	CHECK(WithoutProfile(asked, FrameGenMode::Mako, Because::NoProfile).upscaler->asked == UpscalerName(UpscalerKind::Hlx));
}

PICTURE_TEST(StatusWayIn) { // that there is no profile is only said once it matters: not while the game's PSSR calls may still become the way
	CHECK(WayInto(false, PssrWay::None) == WayIn::None && WayInto(false, PssrWay::NotKnownYet) == WayIn::NotKnownYet);
	CHECK(WayInto(false, PssrWay::Open) == WayIn::There);
	for (const auto pssr: {PssrWay::None, PssrWay::NotKnownYet, PssrWay::Open}) CHECK(WayInto(true, pssr) == WayIn::There);
}

PICTURE_TEST(StatusAsAsked) {
	CHECK(UpscalerState(Running()).AsAsked() && UpscalerState(Running()).asked == "HLX FSR 4.1.2 Lite" && UpscalerState(RunsWithPssr()).AsAsked());
	auto f     = Running();
	f.upscaler = UpscalerKind::Game;
	f.start_failed = f.jitter_refused = f.frame_failed = true;
	CHECK(UpscalerState(f).AsAsked()); // nothing of Kyty's was asked for
	f.own_lent = true; // it is on its way back
	CHECK(UpscalerState(f).AsAsked());
	f.own_waits = true;
	CHECK(Is(f, "Plain scaling (softer)", Because::Memory, Lasts::Waits) && UpscalerState(f).asked == "Game");
	f          = Running();
	f.own_lent = f.start_failed = true; // what runs instead is not the game's either
	CHECK(Is(f, "Plain scaling (softer)", "could not start"));
	f                 = Running();
	f.title_supported = f.runs = false;
	CHECK(UpscalerState(f).AsAsked());
	f              = Running();
	f.stood_in_for = UpscalerKind::HlxFull; // it runs, as the smaller one
	CHECK(Is(f, "HLX FSR 4.1.2 Lite", "not part of the upscaler files") && UpscalerState(f).asked == "HLX FSR 4.1.2 Full");
	f.pssr     = true;
	f.packets  = RunsWithPssr().packets;
	CHECK(Is(f, "HLX FSR 4.1.2 Lite", "not part of the upscaler files"));
}

PICTURE_TEST(StatusOfTheRun) {
	for (const bool pssr: {false, true}) {
		const std::string instead = pssr ? "Plain scaling (softer)" : "Game";
		const auto        with    = [pssr](auto set) {
            auto f = pssr ? RunsWithPssr() : Running();
            f.runs = false;
            set(f);
            return f;
		};
		CHECK(Is(with([](auto& f) { f.not_built = f.frame_failed = true; }), instead, "not set up on this PC yet", Lasts::Waits));
		CHECK(Is(with([](auto& f) { f.frame_failed = f.start_failed = f.files_missing = true; }), instead, "stopped by itself"));
		CHECK(Is(with([](auto& f) { f.frame_failed = f.no_memory = true; }), instead, "not enough memory"));
		CHECK(Is(with([](auto& f) { f.start_failed = f.files_missing = f.no_memory = true; }), instead, "files are missing"));
		// It comes back by itself: that is a wait, and no fallback. The player's choice stays, and no dialog opens over the game.
		for (const bool at_start: {false, true}) {
			const auto a = with([at_start](auto& f) { (at_start ? f.start_failed : f.frame_failed) = f.no_memory = f.waits_for_room = true; });
			CHECK(Is(a, instead, Because::Memory, Lasts::Waits));
			const auto     row = UpscalerRow(UpscalerState(a), std::nullopt, a);
			const Fallback told = Told(*row);
			CHECK(!FallbackLasting(told) && !BetweenScenes(told));
			CHECK(FallbackText(told) == "HLX FSR 4.1.2 Lite paused: needs memory");
		}
		// The same for a server that was late: what is known of that is told, and the choice stays.
		for (const bool at_start: {false, true}) {
			const auto a = with([at_start](auto& f) { (at_start ? f.start_failed : f.frame_failed) = f.waits_for_room = true; });
			CHECK(Is(a, instead, Because::NoAnswer, Lasts::Waits));
			const auto row = UpscalerRow(UpscalerState(a), std::nullopt, a);
			CHECK(!FallbackLasting(Told(*row)));
		}
		CHECK(Is(with([](auto& f) { f.start_failed = f.no_memory = f.waits_for_room = f.files_missing = true; }), instead, "files are missing"));
		CHECK(Is(with([](auto& f) { f.start_failed = f.no_memory = f.waits_for_room = f.gpu_stuck = true; }), instead, "Restart the game"));
		CHECK(Is(with([](auto& f) { f.start_failed = f.no_memory = true; }), instead, "not enough memory"));
		CHECK(Is(with([](auto& f) { f.start_failed = true; }), instead, "could not start"));
		CHECK(Is(with([](auto& f) { f.start_failed = f.gpu_stuck = f.files_missing = true; }), instead, "Restart the game"));
		CHECK(Is(with([](auto& f) { f.frame_failed = f.gpu_stuck = true; }), instead, "stopped by itself")); // (this run's own end)
		CHECK(!Is(with([](auto& f) { f.gpu_stuck = true; }), instead, "Restart the game")); // (nothing has been refused yet)
		// One in the game's own frame says why.
		CHECK(Is(with([](auto& f) { f.start_failed = true, f.why_not = "a made-up reason"; }), instead, "It could not start: a made-up reason"));
		CHECK(Is(with([](auto& f) { f.frame_failed = true, f.why_not = "a made-up reason"; }), instead, "It stopped: a made-up reason"));
		CHECK(Is(with([](auto& f) { f.start_failed = f.no_memory = true, f.why_not = "a made-up reason"; }), instead, "not enough memory"));
	}
}

PICTURE_TEST(StatusOfTheInput) {
	auto f         = Running();
	f.input_proven = false;
	CHECK(Is(f, "Game", "first 3D scene", Lasts::Starts));
	f.start_failed = true; // (from an earlier try: what the input lacks comes first)
	CHECK(Is(f, "Game", "first 3D scene", Lasts::Starts));
	f.input_unreadable = true;
	CHECK(Is(f, "Game", "can't read this game's picture"));
	f.packets_refused = true; // Pro mode: there is nothing of the game's to go back to
	CHECK(Is(f, "Off", Because::PssrUnknown));
	f.old_profile = true;
	CHECK(Is(f, "Off", Because::OldProfile));
	f.input_proven = true; // (its TAA runs, and the upscaler with it)
	f.start_failed = false;
	CHECK(UpscalerState(f).AsAsked());

	f = Running();
	f.runs = false;
	CHECK(Is(f, "Game", "", Lasts::Starts));
	// Each reason goes before the ones set so far; that the TAA is still measured goes behind all others.
	f.calibrating = true;
	CHECK(Is(f, "Game", "learning", Lasts::Waits));
	f.calibration_waits = true; // (a minute of play would change nothing)
	CHECK(Is(f, "Game", Because::Memory, Lasts::Waits));
	f.images_refused = true;
	CHECK(Is(f, "Game", Because::SceneUnusable, Lasts::Waits));
	f.images_refused = false;
	f.jitter_refused = true;
	CHECK(Is(f, "Game", Because::SceneUnusable, Lasts::Waits));
	f.refused_size = {1600, 900};
	CHECK(Is(f, "Game", "1600x900", Lasts::Waits));
	f.hdr_refused = true;
	CHECK(Is(f, "Game", "without HDR"));
	f.hdr_refused = false;
	f.sdr_refused = true; // (and nobody waits for it: the player can change that)
	CHECK(Is(f, "Game", Because::OnlyHdr));
	for (const auto& why: {Cause {Because::OffBy, "KYTY_QSSR_TAA=0"}, Cause {Because::NotHere}, Cause {Because::QssrNoCopy}, Cause {Because::NeedsFixed, "QSSR"}}) { // an upscaler of the game's own frame, and no place in that
		f.no_place = why;
		CHECK(Is(f, "Game", WhyText(why)) && UpscalerState(f).why.code == why.code);
		auto packets     = RunsWithPssr();
		packets.no_place = why;
		CHECK(UpscalerState(packets).why.code == why.code);
	}
}

// The server is up, and no frame comes to it.
PICTURE_TEST(StatusOfAnIdleUpscaler) {
	auto f         = Running();
	f.idle_seconds = 4.9;
	f.idle_refused = true;
	CHECK(UpscalerState(f).AsAsked());
	f.idle_seconds = 5;
	CHECK(Is(f, "Game", Because::SceneUnusable, Lasts::Waits));
	f                = Running();
	f.idle_seconds   = 60;
	f.images_refused = true; // what is known more closely goes first
	CHECK(Is(f, "Game", Because::SceneUnusable, Lasts::Waits));
	f              = RunsWithPssr(); // packets have a time of their own
	f.idle_seconds = 60;
	CHECK(UpscalerState(f).AsAsked());
}

// A network that is for one render size: a build of a moment is not worth a word, a long one is, and so is a game that never leaves it one size for long.
PICTURE_TEST(StatusOfTheNetworksSize) {
	for (const bool pssr: {false, true}) {
		auto        f    = pssr ? Plain("layout", 0.2) : Running();
		const char* runs = pssr ? kPlainScaling : "Game";
		f.build_seconds  = 0.4;
		CHECK(UpscalerState(f).AsAsked());
		f.build_seconds = 5;
		CHECK(Is(f, runs, Because::NewSize, Lasts::Waits));
		f.build_seconds = 0;
		f.size_moves    = true;
		CHECK(Is(f, runs, Because::SizeMoves, Lasts::Waits));
		f.frame_failed = true;
		CHECK(Is(f, runs, "It stopped by itself"));
	}
}

// The upscaler runs or could, and the game shows nothing for it: a menu, or a scene drawn by a pass the profile does not name. Waiting, not failed.
PICTURE_TEST(StatusWithoutAScene) {
	for (const bool runs: {true, false}) { // (it can also be that no frame has come to start it)
		auto f     = Running();
		f.runs     = runs;
		f.idle_seconds = 5;
		CHECK(Is(f, "Game", Because::NoScene, Lasts::Waits) && UpscalerState(f).between);
		const auto a = UpscalerState(f);
		CHECK(FallbackText(Told(a)) == "HLX FSR 4.1.2 Lite paused: no 3D scene");
		CHECK(BetweenScenes(Told(a)) && !BetweenScenes(Told({.asked = a.asked, .runs = a.runs, .why = {Because::FirstScene}, .state = FallbackState::Paused})));
		// Whatever keeps it from running is said before that, and that it learns the picture.
		f.calibrating = true;
		CHECK(Is(f, "Game", Because::Learning, Lasts::Waits) && !UpscalerState(f).between);
		f.images_refused = true;
		CHECK(Is(f, "Game", Because::SceneUnusable, Lasts::Waits) && !UpscalerState(f).between);
		f.frame_failed = true;
		CHECK(Is(f, "Game", "stopped by itself"));
	}
}

PICTURE_TEST(StatusOfFactsNobodyFilledIn) { // plain data: every one of them has an answer by itself
	CHECK(UpscalerState({}).AsAsked());
	UpscalerFacts f;
	f.upscaler        = UpscalerKind::Hlx;
	f.title_supported = f.input_proven = true;
	CHECK(Is(f, "Game", "", Lasts::Starts)); // (nothing is said to be measured)
}

PICTURE_TEST(StatusOfTheBackend) { // of the one upscaler that has two
	const auto row = BackendRow(UpscalerKind::HlxDlss, true, true);
	CHECK(row && row->asked == "Vulkan" && row->runs.name == "D3D12" && row->runs.value == "d3d12" && row->why.code == Because::VulkanNoStart && row->state == FallbackState::Off);
	CHECK(!BackendRow(UpscalerKind::HlxDlss, false, true) && !BackendRow(UpscalerKind::HlxDlss, true, false));
	for (const auto up: {UpscalerKind::Game, UpscalerKind::Fsr3, UpscalerKind::Hlx, UpscalerKind::HlxFull}) CHECK(!BackendRow(up, true, true));
}

PICTURE_TEST(StatusOfPackets) {
	const std::string plain = "Plain scaling (softer)";
	auto              f     = RunsWithPssr();
	f.packets.taken         = 0;
	CHECK(Is(f, "no upscaler yet", "", Lasts::Starts));
	f.packets.unwritten_ms = -1;
	CHECK(Is(f, "no upscaler yet", "first 3D scene", Lasts::Starts));
	f                      = RunsWithPssr();
	f.packets.unwritten_ms = 4999;
	CHECK(UpscalerState(f).AsAsked());
	f.packets.unwritten_ms = 5000;
	CHECK(Is(f, "Off", "can't use this game's PSSR picture"));

	// A game that makes no packets for a VR headset: its own upscaler makes that picture, before the first packet and after some, until it is back on the TV.
	for (const int64_t unwritten: {int64_t {-1}, int64_t {0}, int64_t {60000}}) {
		f                      = RunsWithPssr();
		f.packets.unwritten_ms = unwritten;
		f.packets.in_headset   = true;
		CHECK(Is(f, "Game", "in VR", Lasts::Waits) && BetweenScenes(Told(UpscalerState(f))));
	}
	f.packets.unwritten_ms    = -1; // (its own TAA is what makes that picture: "in VR" says why, "doesn't use PSSR" would not)
	f.packets.own_taa_seconds = 5;
	CHECK(GoesItsOwnWay(f.packets) && Is(f, "Game", "in VR", Lasts::Waits));
	f.files_missing = f.start_failed = true; // (what lasts is said first)
	CHECK(Is(f, plain, "files are missing"));

	CHECK(Is(Plain("starting", 0), plain, "", Lasts::Starts) && Is(Plain("starting", 60), plain, "", Lasts::Starts));
	f               = Plain("starting", 0); // the first start: the picture is there, and plain scaling makes it
	f.packets.taken = 0;
	CHECK(Is(f, plain, "", Lasts::Starts));
	CHECK(UpscalerState(Plain("busy", 4.9)).AsAsked());
	CHECK(UpscalerState(Plain(nullptr, 60)).AsAsked() && UpscalerState(Plain("starting", -1)).AsAsked()); // plain scaling writes none
	CHECK(Is(Plain("busy", 5), plain, "keep up", Lasts::Waits) && Is(Plain("pack", 5), plain, "keep up", Lasts::Waits));
	CHECK(Is(Plain("memory", 5), plain, "free memory", Lasts::Waits) && Is(Plain("settings", 5), plain, "Frame generation"));
	CHECK(Is(Plain("contract", 5), plain, "can't use this game's PSSR picture"));
	CHECK(Is(Plain("layout", 5), plain, "restarting", Lasts::Waits) && Is(Plain("unavailable", 5), plain, "restarting", Lasts::Waits));

	// Some of the packets, again and again, are not what the title's file says. The last one was upscaled.
	f                     = RunsWithPssr();
	f.packets.unfit_often = true;
	CHECK(Is(f, plain, Because::SceneUnusable, Lasts::Waits));
	f.packets.idle_seconds = 5; // (they have stopped)
	CHECK(Is(f, "Game", Because::NoScene, Lasts::Waits));

	// The game goes its own way with the route open: at a setting or in a scene of its own its TAA runs, and no packet comes.
	f                         = RunsWithPssr();
	f.packets.unwritten_ms    = -1;
	f.packets.own_taa_seconds = 5;
	CHECK(Is(f, "Game", "doesn't use PSSR", Lasts::Waits) && GoesItsOwnWay(f.packets));
	f.no_place = {Because::QssrUnknown}; // (what an upscaler lacks is not the reason)
	CHECK(Is(f, "Game", "doesn't use PSSR", Lasts::Waits));
	// It is not the game's choice when Kyty has refused it something: for a moment nothing is said of that, and never the wrong thing.
	f.packets.refused         = "the memory it gives does not fit";
	f.packets.refused_seconds = 4.9;
	CHECK(!Is(f, "Game", "doesn't use PSSR", Lasts::Waits) && !GoesItsOwnWay(f.packets));
	f.packets.refused_seconds = 5;
	CHECK(Is(f, "Game", "Kyty refused the game its PSSR: the memory it gives does not fit"));
	f.packets.in_headset = true;
	CHECK(!Is(f, "Game", "Kyty refused"));
	f.packets.in_headset = false;
	f.packets.refused.clear();
	f                         = RunsWithPssr();
	f.packets.own_taa_seconds = 60;
	f.packets.idle_seconds    = 4.9;
	CHECK(UpscalerState(f).AsAsked()); // both: a TAA of another picture beside it
	f.packets.idle_seconds = 5;
	CHECK(Is(f, "Game", "doesn't use PSSR", Lasts::Waits));
	// Neither is seen, in a menu, a movie, or a scene whose TAA the profile does not name: the picture is the game's all the same. The next packet's is Kyty's.
	f.packets.own_taa_seconds = 0;
	CHECK(Is(f, "Game", Because::NoScene, Lasts::Waits) && UpscalerState(f).between && !GoesItsOwnWay(f.packets) && BetweenScenes(Told(UpscalerState(f))));
	f.packets.unwritten_ms = 60000; // (what the last packets were like is over)
	CHECK(Is(f, "Game", Because::NoScene, Lasts::Waits));
	f.packets.unwritten_ms = 0;
	f.packets.idle_seconds = 4.9;
	CHECK(UpscalerState(f).AsAsked());
	f.packets.idle_seconds = 5;
	f.packets.own_taa_seconds = 60;
	f.upscaler                = UpscalerKind::Game;
	CHECK(UpscalerState(f).AsAsked());

	f          = Plain("own", 5);
	f.upscaler = UpscalerKind::Game; // no upscaler at all: that lasts until one is chosen
	CHECK(Is(f, plain, "Choose another"));
	f.packets.plain_seconds = 4;
	CHECK(UpscalerState(f).AsAsked());
	f                  = Plain("busy", 60);
	f.packets.upscaled = false; // a diagnostic mode
	CHECK(UpscalerState(f).AsAsked());
}

PICTURE_TEST(StatusRefusal) {
	Refusal refusal;
	auto    f     = Running();
	f.runs        = false;
	auto       at = UpscalerRow(UpscalerState(f), refusal.Get(), f);
	CHECK(at && at->runs.name == "Game" && at->state == FallbackState::Starting);
	refusal.Set(UpscalerKind::HlxDlss, {Because::NotInFiles});
	at = UpscalerRow(UpscalerState(f), refusal.Get(), f);
	CHECK(at && at->asked == "HLX DLSS (Model E)" && at->runs.name == "HLX FSR 4.1.2 Lite" && at->runs.value == "hlx_fsr4" && at->why.code == Because::NotInFiles && at->state == FallbackState::Off);
	f.pssr = true;
	CHECK(UpscalerRow(UpscalerState(f), refusal.Get(), f)->runs.name == "HLX FSR 4.1.2 Lite");
	f.pssr     = false;
	f.upscaler = UpscalerKind::Game;
	CHECK(UpscalerRow(UpscalerState(f), refusal.Get(), f)->runs.name == "Game");
	f.pssr = true;
	CHECK(UpscalerRow(UpscalerState(f), refusal.Get(), f)->runs.value == kPlain);
	refusal.Forget();
	CHECK(!refusal.Get() && !UpscalerRow(UpscalerState(Running()), refusal.Get(), Running()));
}

PICTURE_TEST(StatusTextLines) {
	CHECK(StatusText({}).empty() && StatusText({.as_asked = false, .upscaler_ms = 5}).empty() && StatusText({.as_asked = true}).empty());
	CHECK(StatusText({.as_asked = true, .upscaler_ms = 5.04}) == "Upscaler 5.0 ms");
	CHECK(StatusText({.as_asked = true, .upscaler_ms = 5, .old_profile = true}).find("Old upscaler profile: update all of Kyty \xc2\xb7 Upscaler 5.0 ms") != std::string::npos);
	CHECK(StatusText({.output_unused = true, .sized_in_play = true}) == "Upscale to needs Render resolution: Fixed");
	CHECK(StatusText({.output_unused = true}) ==
	      "Upscale to needs Render resolution: Fixed, then a restart");
	CHECK(StatusText({.sized_in_play = true}).empty());
	const auto all = StatusText({.as_asked = true, .upscaler_ms = 5, .size_no_effect = true, .slower_shaders = true});
	CHECK(all.find("ms \xc2\xb7 Render resolution works only") != std::string::npos && all.find("4K output \xc2\xb7 Slower version runs") != std::string::npos);
}

int g_lines = 0;
PICTURE_TEST(TurnsAlternate) {
	LogSetSink([](const char*) { g_lines++; });
	g_lines = 0;
	Turns always(0);
	CHECK(always.Ours(1) && always.Ours(100) && g_lines == 0);
	Turns turns(2);
	CHECK(turns.Ours(10) && turns.Ours(11.9) && !turns.Ours(12) && !turns.Ours(13.9) && turns.Ours(14) && !turns.Ours(16.5));
	CHECK(g_lines == 4);
	LogSetSink(nullptr);
}

// "Upscale to" below the render size: the row says what it makes and why, without a dialog, for the choice holds again by itself.
PICTURE_TEST(StatusOfAKeptOutput) {
	const auto row = AsFallback("output", KeptOutputRow(1440));
	CHECK(FallbackText(row) == "4K, not 1440p: render size larger" && RowStateOf(row).word == "makes 4K" && RowStateOf(row).below == "Render size larger");
	CHECK(ComesBack(row) && RowStateOf(row).why.starts_with("The game renders larger than that.") && RunningName({row}, RowKey::Output, "1440p") == "4K");
}
