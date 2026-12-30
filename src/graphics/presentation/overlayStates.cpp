#include "graphics/presentation/overlayStates.h"

#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/upscalerStatus.h"

#include <cmath>
#include <iterator>
#include <optional>
#include <string_view>

namespace Libs::Graphics::OverlayRules {

namespace {

namespace PC = Picture::Control;
namespace FG = Picture::FrameGen;
using Picture::Upscale::Kind;

std::optional<Kind> KindNamed(const std::string& name) {
	for (size_t i = 0; i < static_cast<size_t>(Kind::Count); i++) {
		if (name == PC::UpscalerName(static_cast<Kind>(i))) {
			return static_cast<Kind>(i);
		}
	}
	return std::nullopt;
}

FG::Mode ModeNamed(const std::string& name) {
	for (const auto& generator: FG::kModes) {
		if (name == PC::FrameGenName(generator.mode)) {
			return generator.mode;
		}
	}
	return FG::Mode::Off;
}

const char* Cadence(FG::Mode mode) {
	return FG::Of(mode).dynamic ? "dynamic" : "2x";
}

} // namespace

const char* ShortName(Kind upscaler) {
	switch (upscaler) {
		case Kind::Fsr3: return "FSR 3.1";
		case Kind::Hlx:
		case Kind::HlxFull: return "FSR 4";
		case Kind::HlxDlss: return "DLSS";
		case Kind::Game:
		case Kind::Count: break;
	}
	return "";
}

const char* LongName(Kind upscaler) {
	switch (upscaler) {
		case Kind::Hlx: return "FSR 4 Lite";
		case Kind::HlxFull: return "FSR 4 Full";
		default: return ShortName(upscaler);
	}
}

const char* ShortName(FG::Maker maker) {
	switch (maker) {
		case FG::Maker::Fsr3: return "FSR 3.1";
		case FG::Maker::Mako: return "MAKO";
		case FG::Maker::None: break;
	}
	return "";
}

std::string ShortReason(const std::string& why) {
	struct Known {
		const char *sentence, *words;
	};
	// OverlayStatesTests.cpp asks upscalerStatus.cpp and frameGenStatus.cpp for every sentence they have: none may be missing here.
	static constexpr Known kKnown[] = {
	    {PC::kWaitsForMemory, "memory"},
	    {"there was not enough memory for it", "no memory"},
	    {"Kyty sets it up at the next game start (about 5 minutes, needs internet)", "next start"},
	    {"an upscaler got stuck twice. Restart the game to use one again", "restart the game"},
	    {"frame generation got stuck twice. Restart the game to use it again", "restart the game"},
	    {"it stopped by itself", "stopped"},
	    {"it could not start", "didn't start"},
	    {"MAKO FG's own program has no dynamic mode. Choose another MAKO FG variant for it", "no dynamic mode"},
	    {"its files are missing", "files missing"},
	    {PC::kNotInTheFiles, "not in files"},
	    {"it can't use this game's PSSR picture", "PSSR unusable"},
	    {"the chosen Frame generation does not work with PSSR", "not with this FG"},
	    {"it is restarting", "restarting"},
	    {"it can't keep up with the game right now", "too slow now"},
	    {"Kyty's upscalers can't read this game's picture", "can't read game"},
	    {"Kyty's upscalers work only without HDR in this game", "only without HDR"},
	    {PC::kFirstScene, "no 3D scene yet"},
	    {"the game hasn't drawn a scene it can use yet", "no 3D scene yet"},
	    {PC::kNoSceneNow, "no 3D scene"},
	    {PC::kUnusable, "can't use scene"},
	    {"this scene's depth and motion can't be used", "can't use scene"},
	    {"this game's depth and motion can't be used", "can't use scene"},
	    {"Kyty can't tell which frame the game is showing", "can't use picture"},
	    {"Kyty can't tell when the game's frames are finished", "can't use picture"},
	    {"it can't use this game's picture format", "picture format"},
	    {PC::kLearnsPicture, "learning, 1 min"},
	    {PC::kPacketsUnknown, "PSSR unknown"},
	    {PC::kOldProfile, "old Kyty file"},
	    {PC::kSizeMoves, "size changes"},
	    {PC::kNewSize, "new size"},
	    {PC::kNoProfile, "not for this game"},
	    {PC::kProfileUnusable, "profile unusable"},
	    {PC::kProfileOfOther, "other version"},
	    {"the upscaler starts first", "upscaler first"},
	    {"the images of its last run are still in use", "last run ending"},
	};
	for (const auto& known: kKnown) {
		if (why == known.sentence) {
			return known.words;
		}
	}
	constexpr std::string_view SIZE = "this scene is ";
	if (const auto end = why.find(','); why.starts_with(SIZE) && end != std::string::npos) {
		return "size " + why.substr(SIZE.size(), end - SIZE.size());
	}
	return "";
}

Feature UpscalerFeature(Kind asked, const PC::Fallback* fallback) {
	if (fallback != nullptr) { // (a choice that was refused, or that the title has no way in for, is not the one in use)
		asked = KindNamed(fallback->asked).value_or(asked);
	}
	Feature f {.name = ShortName(asked), .state = State::AsAsked, .reason = {}, .instead = {}};
	if (asked == Kind::Game || fallback == nullptr) {
		return f;
	}
	f.reason = ShortReason(fallback->why);
	if (!PC::FallbackLasting(*fallback)) {
		f.state = fallback->why.empty() ? State::Starts : State::Paused;
		return f;
	}
	if (const auto runs = KindNamed(fallback->running); runs && *runs != Kind::Game && *runs != asked) {
		f.state   = State::Instead;
		f.instead = LongName(*runs);
		f.name    = std::string(ShortName(*runs)) != ShortName(asked) ? ShortName(asked) : asked == Kind::HlxFull ? "Full" : "Lite";
		return f;
	}
	f.state = State::Off;
	return f;
}

std::string UpscalerThatRuns(Kind asked, const PC::Fallback* fallback) {
	if (fallback == nullptr) {
		return LongName(asked);
	}
	const auto runs = KindNamed(fallback->running);
	return PC::FallbackLasting(*fallback) && runs ? LongName(*runs) : "";
}

std::string GameUpscalerText(Picture::Titles::OwnUpscaler found, const std::string& said, const PC::Fallback* fallback) {
	using Own = Picture::Titles::OwnUpscaler;
	if (found == Own::None || (fallback != nullptr && fallback->running == PC::kPlainScaling)) {
		return "plain scaling";
	}
	const std::string name = !said.empty() ? said : found == Own::Taa ? "TAA" : found == Own::Fsr3 ? "FSR 3" : "";
	return name.empty() ? "Game" : name + " (game)";
}

Feature FrameGenFeature(const FrameGenFacts& facts) {
	Feature f;
	if (facts.chosen == FG::Mode::Off) {
		if (const auto wanted = facts.row != nullptr && PC::FallbackLasting(*facts.row) ? ModeNamed(facts.row->asked) : FG::Mode::Off; wanted != FG::Mode::Off) {
			f = {.name = Cadence(wanted), .state = State::Off, .reason = ShortReason(facts.row->why), .instead = {}};
		}
		return f;
	}
	f.name = Cadence(facts.chosen);
	if (facts.now.state == FG::State::Failed) {
		f.state  = State::Off;
		f.reason = facts.row != nullptr ? ShortReason(facts.row->why) : "";
		return f;
	}
	const bool runs = facts.now.state == FG::State::Running;
	if (!runs || facts.now.why == FG::Why::Frames) { // (with Frames it may run, and makes nothing from the frames there are)
		const bool waits = facts.now.why != FG::Why::None;
		f.state          = waits || facts.now.state == FG::State::Paused || facts.now.state == FG::State::Refused ? State::Paused : State::Starts;
		f.reason         = FG::OfMemory(facts.now.why) ? "memory" : waits && facts.pause != nullptr ? ShortReason(facts.pause->why) : "";
		return f;
	}
	if (facts.inputs != nullptr) {
		f.state  = State::Paused;
		f.reason = ShortReason(facts.inputs->why);
		return f;
	}
	if (facts.room != nullptr) {
		f.state         = facts.room->running == PC::kFrameGenIdle ? State::NotNeeded : State::Paused;
		const double hz = facts.limit > 0 ? facts.limit : facts.refresh_hz;
		f.reason        = hz > 0 ? (facts.limit > 0 ? "limit " : "") + std::to_string(std::lround(hz)) + (facts.limit > 0 ? "" : " Hz") : "";
		return f;
	}
	if (facts.cadence != nullptr && facts.cadence->running == PC::FrameGenName(facts.chosen)) {
		f.instead = std::string("FG ") + Cadence(facts.chosen);
		f.name    = FG::Of(facts.chosen).dynamic ? "2x" : "dynamic";
		f.state   = State::Instead;
	}
	return f;
}

} // namespace Libs::Graphics::OverlayRules
