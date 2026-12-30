// The states of the upscaler and the frame generation in the performance overlay (graphics/presentation/overlayStates.h).
#include "graphics/presentation/overlayStates.h"

#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/framegen/unusableFrames.h"
#include "graphics/picture/titles/ownUpscaler.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace PC = Picture::Control;
namespace FG = Picture::FrameGen;
using namespace Libs::Graphics::OverlayRules;
using Picture::Upscale::Kind;

namespace {

int g_failed = 0;

void Expect(const char* what, const std::string& got, const std::string& want) {
	if (got != want) {
		g_failed++;
		std::printf("failed: %s: \"%s\", not \"%s\"\n", what, got.c_str(), want.c_str());
	}
}

std::string Tail(const Running& running) {
	std::string text;
	for (const auto& part: TailParts(running)) {
		text += (text.empty() ? "" : " | ") + part.text;
	}
	return text;
}
std::string Upscaler(Kind asked, const PC::Fallback* fallback = nullptr) {
	return Tail({UpscalerFeature(asked, fallback), {}});
}
// Every sentence of the menu has its words here, and they are few.
void Known(const std::string& why) {
	const std::string words = ShortReason(why);
	if (why.empty() || (!words.empty() && words.size() <= 17)) return;
	g_failed++;
	std::printf("failed: no short reason for \"%s\" (\"%s\")\n", why.c_str(), words.c_str());
}
void AllReasons() {
	using F = PC::UpscalerFacts;
	int        asked = 0;
	const auto ask   = [&asked](auto change) {
		F f;
		f.upscaler        = Kind::HlxDlss;
		f.title_supported = f.input_proven = f.runs = true;
		change(f);
		const auto a = PC::UpscalerState(f);
		if (a.running.empty()) g_failed++, std::printf("failed: case %d is as asked\n", asked);
		Known(a.why);
		asked++;
	};
	ask([](F& f) { f.not_built = true; });
	ask([](F& f) { f.start_failed = f.gpu_stuck = true; });
	ask([](F& f) { f.frame_failed = f.waits_for_room = true; });
	ask([](F& f) { f.frame_failed = f.no_memory = true; });
	ask([](F& f) { f.frame_failed = true; });
	ask([](F& f) { f.start_failed = true; });
	ask([](F& f) { f.start_failed = f.files_missing = true; });
	ask([](F& f) { f.input_proven = false; });
	ask([](F& f) { f.input_proven = false, f.input_unreadable = true; });
	ask([](F& f) { f.input_proven = false, f.packets_refused = true; });
	ask([](F& f) { f.input_proven = false, f.packets_refused = f.old_profile = true; });
	ask([](F& f) { f.hdr_refused = true; });
	ask([](F& f) { f.refused_size = {1920, 1080}; });
	ask([](F& f) { f.images_refused = true; });
	ask([](F& f) { f.calibrating = true; });
	ask([](F& f) { f.size_moves = true; });
	ask([](F& f) { f.build_seconds = 6; });
	ask([](F& f) { f.idle_seconds = 6; });
	ask([](F& f) { f.stood_in_for = Kind::HlxFull, f.upscaler = Kind::Hlx; });
	for (const char* code: {"memory", "contract", "settings", "layout", "busy"}) {
		ask([code](F& f) { f.pssr = true, f.packets = {.upscaled = true, .plain_seconds = 6, .plain_reason = code, .unwritten_ms = 0, .taken = 1}; });
	}
	for (int i = 0; i <= static_cast<int>(FG::Why::TooSlow); i++) Known(PC::FrameGenWaitsFor({FG::State::Paused, static_cast<FG::Why>(i)}));
	for (int i = 0; i <= static_cast<int>(Picture::NoGuides::NoNumber); i++) Known(PC::WhyNoGuides(static_cast<Picture::NoGuides>(i)));
	for (const char* why: {FG::Words(FG::Unfit::Format), FG::Words(FG::Unfit::Guides), FG::Words(FG::Unfit::TooSlow), PC::kNoProfile, PC::kProfileUnusable, PC::kProfileOfOther}) Known(why);
	Expect("a size", ShortReason("this scene is 1920x1080, a size it can't take"), "size 1920x1080");
	Expect("a sentence nobody knows is left out", ShortReason("the moon is full"), "");
}
std::string FrameGeneration(const FrameGenFacts& facts) {
	return Tail({{}, FrameGenFeature(facts)});
}

} // namespace

int main() {
	Expect("the game's own", Upscaler(Kind::Game), "");
	Expect("as asked", Upscaler(Kind::Hlx), "FSR 4");
	{ // The title's own, by its profile, by its title-defaults file, or not known.
		namespace PT = Picture::Titles;
		Picture::Facts::TitleProfile profile;
		const auto                   text = [&profile](const char* said = "", bool pssr = false, const PC::Fallback* row = nullptr) { return GameUpscalerText(PT::OwnUpscalerLabel(PT::FindOwnUpscaler(profile, pssr), said), pssr, row); };
		Expect("no profile", text(), "Game");
		Expect("no profile, but a word", text("TSR"), "TSR (game)");
		profile.taa.emplace();
		Expect("a TAA", text(), "TAA (game)");
		Expect("the file's word wins", text("TSR"), "TSR (game)");
		Expect("PSSR has the picture", text("TSR", true), "plain scaling");
		const PC::Fallback lent {.row = "upscaler", .asked = "", .running = PC::kPlainScaling, .why = "", .source = ""};
		Expect("its memory is lent", text("", false, &lent), "plain scaling");
		profile.taa.reset();
		profile.fsr3.emplace();
		Expect("an FSR 3", text(), "FSR 3 (game)");

		std::string problem;
		for (const auto& file: std::filesystem::directory_iterator(KYTY_TITLE_DEFAULTS)) {
			if (file.path().extension() != ".json") continue;
			const auto said = PT::ReadOwnUpscaler(file.path(), &problem);
			Expect(file.path().filename().c_str(), problem, "");
			if (file.path().stem() == "PPSA07631") Expect("the shipped word", said, "TSR");
		}
		Expect("no file", PT::ReadOwnUpscaler({}, &problem) + problem, "");
		const auto path = std::filesystem::temp_directory_path() / ("own-upscaler-" + std::to_string(getpid()) + ".json");
		for (const char* bad: {"[]", "{", "{\"own_upscaler\": 3}", "{\"own_upscaler\": \"\"}", "{\"own_upscaler\": \"much too long a name\"}", "{\"own_upscaler\": \"a\\nb\"}"}) {
			std::ofstream(path) << bad;
			problem.clear();
			if (!PT::ReadOwnUpscaler(path, &problem).empty() || problem.empty()) Expect(bad, "taken", "refused");
		}
		std::filesystem::remove(path);
	}
	const std::string full = PC::UpscalerName(Kind::HlxFull), lite = PC::UpscalerName(Kind::Hlx), games = PC::UpscalerName(Kind::Game);
	const PC::Fallback by_lite {.row = "upscaler", .asked = full, .running = lite, .why = "it is not there", .source = "start"};
	Expect("another runs", Upscaler(Kind::HlxFull, &by_lite), "FSR 4 Lite, not Full");
	Expect("which one", UpscalerThatRuns(Kind::HlxFull, &by_lite), "FSR 4 Lite");
	const PC::Fallback failed {.row = "upscaler", .asked = lite, .running = games, .why = "it stopped by itself", .source = "kyty"};
	Expect("it failed", Upscaler(Kind::Hlx, &failed), "FSR 4 off: stopped");
	Expect("the game's then", UpscalerThatRuns(Kind::Hlx, &failed), "");
	const PC::Fallback waits {.row = "upscaler", .asked = lite, .running = games, .why = PC::kWaitsForMemory, .source = "kyty", .waits = true};
	Expect("for memory", Upscaler(Kind::Hlx, &waits), "FSR 4 paused: memory");
	const PC::Fallback starts {.row = "upscaler", .asked = lite, .running = games, .why = "", .source = "kyty", .waits = true};
	Expect("it starts", Upscaler(Kind::Hlx, &starts), "FSR 4 starts");
	const PC::Fallback refused {.row = "upscaler", .asked = PC::UpscalerName(Kind::HlxDlss), .running = lite, .why = "its files are missing", .source = "kyty"};
	Expect("a refused choice: the other goes on", Upscaler(Kind::Hlx, &refused), "FSR 4 Lite, not DLSS");
	const PC::Fallback no_way {.row = "upscaler", .asked = lite, .running = games, .why = PC::kNoProfile, .source = "kyty"};
	Expect("no way in", Upscaler(Kind::Game, &no_way), "FSR 4 off: not for this game");
	AllReasons();
	const PC::Fallback strange {.row = "upscaler", .asked = lite, .running = "Off", .why = "x", .source = "kyty"};
	Expect("nothing runs", Upscaler(Kind::Hlx, &strange), "FSR 4 off");

	using FG::Machine;
	using FG::Mode;
	using FG::Why;
	Expect("off", FrameGeneration({}), "");
	FrameGenFacts runs {.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}};
	Expect("2x", FrameGeneration(runs), "FG 2x");
	runs.chosen = Mode::MakoDynamic;
	Expect("dynamic", FrameGeneration(runs), "FG dynamic");
	const PC::Fallback dynamic {.row = "framegen_cadence", .asked = PC::FrameGenName(Mode::Fsr3), .running = PC::FrameGenName(Mode::Fsr3Dynamic), .why = "x", .source = "kyty"};
	runs.chosen  = Mode::Fsr3Dynamic;
	runs.cadence = &dynamic;
	Expect("the other cadence", FrameGeneration(runs), "FG dynamic, not 2x");
	const PC::Fallback guides {.row = "framegen_inputs", .asked = "x", .running = "paused", .why = PC::WhyNoGuides(Picture::NoGuides::Lost), .source = "kyty", .waits = true};
	Expect("no guides", FrameGeneration({.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}, .inputs = &guides}), "FG paused: can't use picture");
	const PC::Fallback nowhere {.row = "framegen", .asked = PC::FrameGenName(Mode::Mako), .running = "Off", .why = PC::kNoProfile, .source = "kyty"};
	Expect("no way in", FrameGeneration({.now = {}, .row = &nowhere}), "FG off: not for this game");
	const PC::Fallback idle {.row = "framegen_room", .asked = "x", .running = PC::kFrameGenIdle, .why = "x", .source = "kyty", .waits = true};
	const PC::Fallback none {.row = "framegen_room", .asked = "x", .running = "paused", .why = "x", .source = "kyty", .waits = true};
	runs = {.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}, .room = &idle, .limit = 60, .refresh_hz = 120};
	Expect("the limit is reached", FrameGeneration(runs), "FG not needed");
	Expect("which limit, in the panels", FrameGenFeature(runs).reason, "limit 60");
	runs.room  = &none;
	runs.limit = 30;
	Expect("no room", FrameGeneration(runs), "FG paused: limit 30");
	runs.limit = 0;
	Expect("no limit", FrameGeneration(runs), "FG paused: 120 Hz");
	for (size_t i = 0; i <= static_cast<size_t>(FG::State::Failed); i++) { // it never says that it runs while it does not
		const auto state = static_cast<FG::State>(i);
		if (state == FG::State::Running || state == FG::State::Off) continue;
		const bool         lost = state == FG::State::Failed;
		const PC::Fallback why {.row = "framegen", .asked = "x", .running = "Off", .why = "it stopped by itself", .source = "kyty"};
		const PC::Fallback pause {.row = "framegen_pause", .asked = "x", .running = "paused", .why = PC::kFirstScene, .source = "kyty", .waits = true};
		Expect("for memory", FrameGeneration({.chosen = Mode::Mako, .now = Machine {state, Why::Memory}, .row = lost ? &why : nullptr}), lost ? "FG off: stopped" : "FG paused: memory");
		Expect("no scene", FrameGeneration({.chosen = Mode::Mako, .now = Machine {state, Why::Frame}, .row = lost ? &why : nullptr, .pause = &pause}), lost ? "FG off: stopped" : "FG paused: no 3D scene yet");
	}
	Expect("it starts", FrameGeneration({.chosen = Mode::Mako, .now = Machine {FG::State::Starting}}), "FG starts");
	const PC::Fallback scene {.row = "framegen_pause", .asked = "x", .running = "paused", .why = "this scene's depth and motion can't be used", .source = "kyty", .waits = true};
	Expect("it could run, and has nothing", FrameGeneration({.chosen = Mode::Mako, .now = Machine {FG::State::Running, Why::Frames}, .pause = &scene}), "FG paused: can't use scene");
	const PC::Fallback slow {.row = "framegen_pause", .asked = "x", .running = "paused", .why = FG::Words(FG::Unfit::TooSlow), .source = "kyty", .waits = true};
	Expect("its pictures come too late", FrameGeneration({.chosen = Mode::Helix, .now = Machine {FG::State::Running, Why::TooSlow}, .pause = &slow}), "FG paused: too slow now");
	Expect("HelixSR runs", FrameGeneration({.chosen = Mode::Helix, .now = Machine {FG::State::Running}}), "FG 2x");
	Expect("HelixSR's dynamic runs", FrameGeneration({.chosen = Mode::HelixDynamic, .now = Machine {FG::State::Running}}), "FG dynamic");
	Expect("its name", ShortName(FG::Maker::Helix), "HelixSR");
	for (size_t i = 1; i < static_cast<size_t>(Kind::Count); i++) {
		if (ShortName(static_cast<Kind>(i))[0] == '\0') Expect("an upscaler without a short name", PC::UpscalerName(static_cast<Kind>(i)), "");
	}
	for (const auto& maker: FG::kGenerators) {
		if (maker.maker != FG::Maker::None && ShortName(maker.maker)[0] == '\0') Expect("a generator without a short name", "", "one");
	}
	std::printf("OverlayStatesTests: %s\n", g_failed == 0 ? "ok" : "failed");
	return g_failed != 0 ? 1 : 0;
}
