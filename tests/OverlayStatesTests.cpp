// The states of the upscaler and the frame generation in the performance overlay (graphics/presentation/overlayStates.h).
#include "graphics/presentation/overlayStates.h"

#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/optionValues.h"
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
std::string Upscaler(Kind asked) {
	return Tail({UpscalerFeature(asked, nullptr), {}});
}
std::string Upscaler(Kind asked, const PC::Fallback& fallback) {
	return Tail({UpscalerFeature(asked, &fallback), {}});
}
PC::Fallback Row(const char* row, const std::string& asked, const PC::Runs& runs, const PC::Cause& why, PC::FallbackState state = PC::FallbackState::Off) {
	return PC::AsFallback(row, {.asked = asked, .runs = runs, .why = why, .state = state});
}
// Every reason of the menu's fits the overlay's line.
void AllReasons() {
	for (size_t i = 1; i < static_cast<size_t>(PC::Because::Count); i++) {
		const PC::Fallback why   = Row("upscaler", PC::UpscalerName(Kind::Hlx), PC::RunsAs(Kind::Game), {static_cast<PC::Because>(i), "120"});
		const std::string  words = UpscalerFeature(Kind::Hlx, &why).reason;
		if (!words.empty() && words.size() <= 18) continue;
		g_failed++;
		std::printf("failed: reason %zu: \"%s\"\n", i, words.c_str());
	}
	Expect("a size", Upscaler(Kind::Hlx, Row("upscaler", "HLX FSR 4.1.2 Lite", PC::RunsAs(Kind::Game), {PC::Because::SizeRefused, "1920x1080"})), "FSR 4 off: not at 1920x1080");
	PC::Fallback script = Row("upscaler", PC::UpscalerName(Kind::Hlx), PC::RunsAs(Kind::Game), {});
	script.why = script.brief = "a sentence of the script's without a code";
	Expect("a reason without a code is left out", Upscaler(Kind::Hlx, script), "FSR 4 off");
	for (const auto& [code, needs]: {std::pair(PC::Because::Memory, true), std::pair(PC::Because::NoMemory, false), std::pair(PC::Because::NoScene, false)}) {
		const auto row = Row("upscaler", PC::UpscalerName(Kind::Hlx), PC::RunsAs(Kind::Game), {code}, PC::FallbackState::Paused);
		Expect("whether it waits for memory", UpscalerFeature(Kind::Hlx, &row).needs_memory ? "yes" : "no", needs ? "yes" : "no");
	}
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
		const PC::Fallback skipped = Row("upscaler", "", PC::RunsAs(Kind::Game), {PC::Because::PssrNotUsed}, PC::FallbackState::Paused);
		Expect("no packets come: the game's, of which no name is known", text("", true, &skipped), "Game");
		const PC::Fallback lent = Row("upscaler", "", {PC::kPlain, PC::kPlainScaling}, {});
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
	using PC::Because;
	using PC::FallbackState;
	const std::string  full = PC::UpscalerName(Kind::HlxFull), lite = PC::UpscalerName(Kind::Hlx);
	const PC::Runs     games = PC::RunsAs(Kind::Game), lites = PC::RunsAs(Kind::Hlx);
	const PC::Fallback by_lite = Row("upscaler", full, lites, {Because::NotInFiles});
	Expect("another runs", Upscaler(Kind::HlxFull, by_lite), "FSR 4 Lite, not Full");
	Expect("which one", UpscalerThatRuns(Kind::HlxFull, &by_lite), "FSR 4 Lite");
	const PC::Fallback failed = Row("upscaler", lite, games, {Because::Stopped});
	Expect("it failed", Upscaler(Kind::Hlx, failed), "FSR 4 off: stopped");
	Expect("the game's then", UpscalerThatRuns(Kind::Hlx, &failed), "");
	const PC::Fallback waits = Row("upscaler", lite, games, {Because::Memory}, FallbackState::Paused);
	Expect("for memory", Upscaler(Kind::Hlx, waits), "FSR 4 paused: needs memory");
	Expect("nothing of Kyty's meanwhile", UpscalerThatRuns(Kind::Hlx, &waits), "");
	Expect("it starts", Upscaler(Kind::Hlx, Row("upscaler", lite, games, {}, FallbackState::Starting)), "FSR 4 starts");
	Expect("paused, and nothing is known", Upscaler(Kind::Hlx, Row("upscaler", lite, games, {}, FallbackState::Paused)), "FSR 4 paused");
	Expect("a refused choice: the other goes on", Upscaler(Kind::Hlx, Row("upscaler", PC::UpscalerName(Kind::HlxDlss), lites, {Because::FilesMissing})), "FSR 4 Lite, not DLSS");
	Expect("no way in", Upscaler(Kind::Game, Row("upscaler", lite, games, {Because::NoProfile})), "FSR 4 off: not for this game");
	AllReasons();
	Expect("nothing runs", Upscaler(Kind::Hlx, Row("upscaler", lite, {PC::kSwitchedOff, "Off"}, {})), "FSR 4 off");
	Expect("plain scaling runs", Upscaler(Kind::Hlx, Row("upscaler", lite, {PC::kPlain, PC::kPlainScaling}, {Because::NoStart})), "FSR 4 off: didn't start");

	using FG::Machine;
	using FG::Mode;
	using FG::Why;
	Expect("off", FrameGeneration({}), "");
	FrameGenFacts runs {.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}};
	Expect("2x", FrameGeneration(runs), "FG 2x");
	runs.chosen = Mode::MakoDynamic;
	Expect("dynamic", FrameGeneration(runs), "FG dynamic");
	const PC::Fallback dynamic = Row("framegen_cadence", PC::FrameGenName(Mode::Fsr3), PC::RunsAs(Mode::Fsr3Dynamic), {Because::DynamicOnly});
	runs.chosen  = Mode::Fsr3Dynamic;
	runs.cadence = &dynamic;
	Expect("the other cadence", FrameGeneration(runs), "FG dynamic, not 2x");
	const PC::Fallback guides = Row("framegen_inputs", "x", {}, {Because::FrameUnknown}, FallbackState::Paused);
	Expect("no guides", FrameGeneration({.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}, .inputs = &guides}), "FG paused: can't use picture");
	const PC::Fallback nowhere = Row("framegen", PC::FrameGenName(Mode::Mako), PC::RunsAs(Mode::Off), {Because::NoProfile});
	Expect("no way in", FrameGeneration({.now = {}, .row = &nowhere}), "FG off: not for this game");
	const PC::Fallback idle = Row("framegen_room", "x", {}, {Because::LimitReached, "60"}, FallbackState::NotNeeded);
	runs                    = {.chosen = Mode::Fsr3, .now = Machine {FG::State::Running}, .room = &idle};
	Expect("the limit is reached", FrameGeneration(runs), "FG not needed");
	Expect("which limit, in the panels", FrameGenFeature(runs).reason, "limit 60 reached");
	const PC::Fallback limited = Row("framegen_room", "x", {}, {Because::Limit, "30"}, FallbackState::Paused), screen = Row("framegen_room", "x", {}, {Because::Screen, "120"}, FallbackState::Paused);
	runs.room = &limited;
	Expect("no room", FrameGeneration(runs), "FG paused: limit 30");
	runs.room = &screen;
	Expect("no limit", FrameGeneration(runs), "FG paused: 120 Hz screen");
	for (size_t i = 0; i <= static_cast<size_t>(FG::State::Failed); i++) { // it never says that it runs while it does not
		const auto state = static_cast<FG::State>(i);
		if (state == FG::State::Running || state == FG::State::Off) continue;
		const bool         lost  = state == FG::State::Failed;
		const PC::Fallback why   = Row("framegen", "x", PC::RunsAs(Mode::Off), {Because::Stopped});
		const PC::Fallback pause = Row("framegen_pause", "x", {}, {Because::FirstScene}, FallbackState::Paused);
		const FrameGenFacts memory {.chosen = Mode::Mako, .now = Machine {state, Why::Memory}, .row = lost ? &why : nullptr};
		Expect("for memory", FrameGeneration(memory), lost ? "FG off: stopped" : "FG paused: needs memory");
		Expect("and it is known as that", FrameGenFeature(memory).needs_memory == !lost ? "yes" : "no", "yes");
		Expect("no scene", FrameGeneration({.chosen = Mode::Mako, .now = Machine {state, Why::Frame}, .row = lost ? &why : nullptr, .pause = &pause}), lost ? "FG off: stopped" : "FG paused: no 3D scene yet");
	}
	Expect("it starts", FrameGeneration({.chosen = Mode::Mako, .now = Machine {FG::State::Starting}}), "FG starts");
	const PC::Fallback scene = Row("framegen_pause", "x", {}, {Because::SceneGuides}, FallbackState::Paused);
	Expect("it could run, and has nothing", FrameGeneration({.chosen = Mode::Mako, .now = Machine {FG::State::Running, Why::Frames}, .pause = &scene}), "FG paused: can't use scene");
	const PC::Fallback slow = Row("framegen_pause", "x", {}, {Because::FramesLate}, FallbackState::Paused);
	Expect("its pictures come too late", FrameGeneration({.chosen = Mode::Helix, .now = Machine {FG::State::Running, Why::TooSlow}, .pause = &slow}), "FG paused: too slow");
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
