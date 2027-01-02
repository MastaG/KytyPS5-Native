#include "graphics/presentation/overlayStates.h"

#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/upscalerStatus.h"

#include <optional>

namespace Libs::Graphics::OverlayRules {

namespace {

namespace PC = Picture::Control;
namespace FG = Picture::FrameGen;
using Picture::Upscale::Kind;

// (What was asked for a fallback has by its name only.)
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

// Why it does not run as asked, into `f`.
void SayWhy(Feature& f, const PC::Fallback* fallback) {
	if (fallback != nullptr && fallback->code != PC::Because::None) {
		f.reason       = fallback->brief;
		f.needs_memory = fallback->code == PC::Because::Memory;
	}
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
		case Kind::Qssr: return "QSSR";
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
		case FG::Maker::Helix: return "HelixSR";
		case FG::Maker::Mako: return "MAKO";
		case FG::Maker::Lsfg: return "LSFG";
		case FG::Maker::Xefg: return "XeFG";
		case FG::Maker::None: break;
	}
	return "";
}

Feature UpscalerFeature(Kind asked, const PC::Fallback* fallback) {
	if (fallback != nullptr) { // (a choice that was refused, or that the title has no way in for, is not the one in use)
		asked = KindNamed(fallback->asked).value_or(asked);
	}
	Feature f {.name = ShortName(asked)};
	if (asked == Kind::Game || fallback == nullptr) {
		return f;
	}
	SayWhy(f, fallback);
	if (!PC::FallbackLasting(*fallback)) {
		f.state = fallback->state == PC::FallbackState::Starting ? State::Starts : State::Paused;
		return f;
	}
	if (const Kind runs = PC::UpscalerOfKey(fallback->value); runs != Kind::Game && runs != asked) {
		f.state   = State::Instead;
		f.instead = LongName(runs);
		f.name    = std::string(ShortName(runs)) != ShortName(asked) ? ShortName(asked) : asked == Kind::HlxFull ? "Full" : "Lite";
		return f;
	}
	f.state = State::Off;
	return f;
}

std::string UpscalerThatRuns(Kind asked, const PC::Fallback* fallback) {
	if (fallback == nullptr) {
		return LongName(asked);
	}
	return PC::FallbackLasting(*fallback) ? LongName(PC::UpscalerOfKey(fallback->value)) : "";
}

std::string GameUpscalerText(const std::string& label, bool pssr, const PC::Fallback* fallback) {
	const bool own = fallback != nullptr && fallback->value == PC::UpscalerKey(Kind::Game); // (it goes its own way with the PSSR route open)
	if (!own && (pssr || (fallback != nullptr && fallback->value == PC::kPlain))) {
		return "plain scaling";
	}
	return label.empty() ? "Game" : label;
}

Feature FrameGenFeature(const FrameGenFacts& facts) {
	Feature f;
	if (facts.chosen == FG::Mode::Off) {
		if (const auto wanted = facts.row != nullptr && PC::FallbackLasting(*facts.row) ? ModeNamed(facts.row->asked) : FG::Mode::Off; wanted != FG::Mode::Off) {
			f = {.name = Cadence(wanted), .state = State::Off};
			SayWhy(f, facts.row);
		}
		return f;
	}
	f.name = Cadence(facts.chosen);
	if (facts.now.state == FG::State::Failed) {
		f.state = State::Off;
		SayWhy(f, facts.row);
		return f;
	}
	const bool runs = facts.now.state == FG::State::Running;
	if (!runs || facts.now.why == FG::Why::Frames || facts.now.why == FG::Why::TooSlow) { // (with these it may run, and shows nothing for the frames there are)
		const bool waits = facts.now.why != FG::Why::None;
		f.state          = waits || facts.now.state == FG::State::Paused || facts.now.state == FG::State::Refused ? State::Paused : State::Starts;
		if (FG::OfMemory(facts.now.why)) { // (the row may come a moment later)
			f.reason       = PC::BriefText({PC::Because::Memory});
			f.needs_memory = true;
		} else if (waits) {
			SayWhy(f, facts.pause);
		}
		return f;
	}
	if (facts.inputs != nullptr) {
		f.state = State::Paused;
		SayWhy(f, facts.inputs);
		return f;
	}
	if (facts.room != nullptr) {
		f.state = facts.room->state == PC::FallbackState::NotNeeded ? State::NotNeeded : State::Paused;
		SayWhy(f, facts.room);
		return f;
	}
	if (facts.cadence != nullptr && facts.cadence->value == PC::FrameGenKey(facts.chosen)) {
		f.instead = std::string("FG ") + Cadence(facts.chosen);
		f.name    = FG::Of(facts.chosen).dynamic ? "2x" : "dynamic";
		f.state   = State::Instead;
	}
	return f;
}

} // namespace Libs::Graphics::OverlayRules
