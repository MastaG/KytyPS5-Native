#include "graphics/picture/control/fallbacks.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string_view>

namespace Picture::Control {

static_assert(std::size(Catalog::kFallbackReasons) == static_cast<size_t>(Because::Count));

const char* StateKey(FallbackState s) {
	switch (s) {
		case FallbackState::Off: return "off";
		case FallbackState::Paused: return "paused";
		case FallbackState::NotNeeded: return "not_needed";
		case FallbackState::Starting: return "starting";
	}
	return "";
}
namespace {
std::string WithDetail(std::string text, const std::string& detail) {
	constexpr std::string_view kDetail = "{x}";
	if (const auto at = text.find(kDetail); at != std::string::npos) text.replace(at, kDetail.size(), detail);
	return text;
}
} // namespace
std::string WhyText(const Cause& cause) {
	return WithDetail(Catalog::kFallbackReasons[static_cast<size_t>(cause.code)].text, cause.detail);
}
std::string BriefText(const Cause& cause) {
	return WithDetail(Catalog::kFallbackReasons[static_cast<size_t>(cause.code)].brief, cause.detail);
}
Cause AgainstCopy(const Upscale::Qssr::CopyFacts& facts, const std::string& again) {
	using enum Upscale::Qssr::Copy;
	if (facts.in_game) return {Because::QssrInGame};
	switch (facts.copy) {
		case NotKnownYet:
		case BeingChecked: return {Because::QssrChecking};
		case None: return {Because::QssrNoCopy};
		case UnknownBuild: return {Because::QssrUnknown, facts.detail};
		case Damaged: return {Because::QssrDamaged};
		case Encrypted: return {Because::QssrEncrypted};
		case Unusable: return {Because::QssrUnusable, facts.detail};
		case Unchecked: return facts.detail.empty() ? Cause {Because::QssrUnchecked} : Cause {Because::QssrNoAnswer, facts.detail};
		case Refused: return facts.detail.empty() ? Cause {Because::QssrRefused} : Cause {Because::QssrRefusedWhy, facts.detail};
		case LookFailed: return {Because::QssrLookFailed, facts.detail};
		case Ready: break;
	}
	return facts.bad_end.empty() || facts.bad_end == again ? Cause {} : Cause {Because::BadEnd};
}
std::string ReasonOf(const Cause& cause) {
	if (cause.code == Because::None) return "";
	return std::string("because:") + Catalog::kFallbackReasons[static_cast<size_t>(cause.code)].code + (cause.detail.empty() ? "" : ":" + cause.detail);
}
Because BecauseOf(const std::string& code) {
	for (size_t i = 0; i < std::size(Catalog::kFallbackReasons); i++) {
		if (code == Catalog::kFallbackReasons[i].code) return static_cast<Because>(i);
	}
	return Because::None;
}
Runs RunsAs(UpscalerKind upscaler) {
	return {UpscalerKey(upscaler), UpscalerName(upscaler)};
}
Runs RunsAs(FrameGenMode framegen) {
	return {FrameGenKey(framegen), FrameGenName(framegen)};
}
Fallback AsFallback(const std::string& row, const Shortfall& s) {
	return {.row = row, .asked = s.asked, .running = s.runs.name, .why = WhyText(s.why), .brief = BriefText(s.why), .source = "kyty", .state = s.state, .keeps = s.keeps, .code = s.why.code, .value = s.runs.value};
}

std::vector<Fallback> ParseFallbacks(const char* v) {
	constexpr size_t      kFields = 7;
	std::vector<Fallback> out;
	const std::string     all = v != nullptr ? v : "";
	size_t                at  = 0;
	while (at < all.size() && out.size() < kMaxFallbacks) {
		size_t end = all.find(';', at);
		if (end == std::string::npos) end = all.size();
		const std::string e = all.substr(at, end - at);
		at                  = end + 1;
		std::array<std::string, kFields> f;
		size_t                           n = 0, p = 0;
		while (n < kFields) {
			const size_t q = e.find('|', p);
			f[n++]         = e.substr(p, q == std::string::npos ? std::string::npos : q - p);
			if (q == std::string::npos) break;
			p = q + 1;
			if (n == kFields) n++; // (one more)
		}
		const bool paused = f[4] == StateKey(FallbackState::Paused);
		if (n != kFields || !(paused || f[4] == StateKey(FallbackState::Off)) || f[0].empty() || f[1].empty() || f[2].empty() || f[0].size() > 32 || e.size() > 600) { // (exactly these fields)
			std::fprintf(stderr, "KYTY_FALLBACKS: not understood, so not shown (a run script of another version?): %.200s\n", e.c_str());
			continue;
		}
		const Because code = BecauseOf(f[6]); // (none of a start's has a detail in its few words)
		out.push_back({.row = f[0], .asked = f[1], .running = f[2], .why = f[3], .brief = code != Because::None ? BriefText({code}) : f[3], .source = "start", .state = paused ? FallbackState::Paused : FallbackState::Off,
		               .code = code, .value = f[5]});
	}
	return out;
}

std::vector<Fallback> MergeFallbacks(const std::vector<Fallback>& start, const std::vector<Fallback>& kyty) {
	std::vector<Fallback> out;
	for (const auto& f: start) {
		const bool newer = std::any_of(kyty.begin(), kyty.end(), [&](const Fallback& k) { return k.row == f.row; });
		if (!newer && out.size() < kMaxFallbacks) out.push_back(f);
	}
	for (const auto& f: kyty) {
		if (out.size() < kMaxFallbacks) out.push_back(f);
	}
	return out;
}

namespace {
// A name within a sentence: the option "Game" is "the game's upscaler" there.
std::string Said(const Fallback& f, const std::string& name) {
	return f.row == "upscaler" && name == OptionLabel(RowKey::Upscaler, 0) ? "the game's upscaler" : name;
}
bool Nothing(const Fallback& f) { // runs in its place
	return f.running.empty() || f.value == kSwitchedOff;
}
std::string Capital(std::string text) {
	if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 'a' + 'A');
	return text;
}
} // namespace

std::string FallbackText(const Fallback& f) {
	const std::string asked = Capital(Said(f, f.asked)), why = f.brief.empty() ? std::string() : ": " + f.brief;
	switch (f.state) {
		case FallbackState::Off: break;
		case FallbackState::Paused: return asked + " paused" + why;
		case FallbackState::NotNeeded: return asked + " not needed" + why;
		case FallbackState::Starting: return asked + " starting";
	}
	if (f.asked.empty()) return f.running + why;
	return (Nothing(f) ? asked + " off" : Capital(Said(f, f.running)) + ", not " + Said(f, f.asked)) + why;
}

std::vector<std::string> FallbackLines(const std::vector<Fallback>& all, const std::function<bool(RowKey)>& has_row) {
	std::vector<std::string> out;
	for (const auto& f: all) {
		if (const RowKey k = FallbackRow(f.row); k == RowKey::Count || (!has_row(k) && FallbackOf(all, k) == &f)) out.push_back(FallbackText(f));
	}
	return out;
}

FallbackNews NewsOf(const Fallback& f) {
	const RowKey      k   = FallbackRow(f.row);
	const std::string why = f.why.empty() ? std::string() : f.why + ".", asked = f.asked.empty() ? std::string() : "Not " + Said(f, f.asked) + ".";
	return {(k == RowKey::Count ? f.row : std::string(RowLabel(k))) + ": " + Capital(f.running), asked + (asked.empty() || why.empty() ? "" : " ") + why};
}

UpscalerOffer OfferOf(const Fallback& f, bool on_pssr, UpscalerKind now) {
	static constexpr Because kFailed[] = {Because::BadEnd, Because::Stopped, Because::StoppedFor, Because::NoStart, Because::NoStartFor, Because::NoMemory};
	if (f.row != RowName(RowKey::Upscaler) || f.source != "kyty" || !FallbackLasting(f) || !f.keeps || std::find(std::begin(kFailed), std::end(kFailed), f.code) == std::end(kFailed)) return {};
	return {.again = true, .fsr3 = on_pssr && now != UpscalerKind::Fsr3 && f.asked != UpscalerName(UpscalerKind::Fsr3)};
}

bool FallbackLasting(const Fallback& f) {
	return f.state == FallbackState::Off;
}
bool ComesBack(const Fallback& f) {
	static constexpr Because kPasses[] = {Because::Memory, Because::NoAnswer, Because::QssrChecking, Because::RenderLarger};
	return FallbackLasting(f) && f.keeps && std::find(std::begin(kPasses), std::end(kPasses), f.code) != std::end(kPasses);
}

std::string UpscalerRunning(const Fallback& f) {
	return f.value == kSwitchedOff ? "no upscaler" : f.running;
}

std::string RunningName(const std::vector<Fallback>& all, RowKey k, const std::string& chosen) {
	std::string name = chosen;
	for (const auto& f: all) {
		if (FallbackRow(f.row) != k) continue;
		const std::string runs = !FallbackLasting(f) ? std::string() : k == RowKey::Upscaler ? UpscalerRunning(f) : f.running;
		if (f.row == RowName(k)) return runs; // (a failure counts before a pause, as in StatusLine)
		if (!name.empty()) name = runs;
	}
	return name;
}

const Fallback* FallbackOf(const std::vector<Fallback>& all, RowKey k) {
	const Fallback* found = nullptr;
	for (const auto& f: all) {
		if (FallbackRow(f.row) == k && (found == nullptr || (FallbackLasting(f) && !FallbackLasting(*found)))) found = &f;
	}
	return found;
}

namespace {
const char* StateWord(FallbackState s) {
	switch (s) {
		case FallbackState::Off: return "off";
		case FallbackState::Paused: return "paused";
		case FallbackState::NotNeeded: return "not needed";
		case FallbackState::Starting: return "starting";
	}
	return "";
}
} // namespace
RowState RowStateOf(const Fallback& f) {
	const bool other = f.row == RowName(RowKey::Output) && FallbackLasting(f) && !Nothing(f); // (it is not off: the picture has another size)
	return {.word = f.asked.empty() ? "not confirmed" : other ? "makes " + f.running : StateWord(f.state), .below = Capital(!f.brief.empty() ? f.brief : Nothing(f) ? std::string() : Said(f, f.running)), .why = f.why};
}

std::vector<OverlayMark> OverlayMarks(const std::vector<Fallback>& all) {
	std::vector<OverlayMark> marks;
	const auto               because = [](const Fallback& f) { return f.brief.empty() || f.state == FallbackState::Starting ? std::string() : ": " + f.brief; };
	if (const auto* f = FallbackOf(all, RowKey::FrameGen); f != nullptr) {
		const bool needed = f->state != FallbackState::NotNeeded;
		if (FallbackLasting(*f) && f->value != kSwitchedOff) { // (the other cadence runs)
			const bool dynamic = Picture::FrameGen::Of(FrameGenOfKey(f->value)).dynamic;
			marks.push_back({dynamic ? "FG dynamic, not 2x" : "FG 2x, not dynamic"});
		} else {
			marks.push_back({std::string("FG ") + StateWord(f->state) + (needed ? because(*f) : std::string()), needed, true});
		}
	}
	if (const auto* f = FallbackOf(all, RowKey::Upscaler); f != nullptr) marks.push_back({std::string("Upscaler ") + StateWord(f->state) + because(*f)});
	return marks;
}

RowKey FallbackRow(const std::string& row) {
	if (row == "upscaler") return RowKey::Upscaler;
	if (row == "framegen" || row == "framegen_cadence" || row == "framegen_inputs" || row == "framegen_pause" || row == "framegen_room") return RowKey::FrameGen;
	if (row == "source") return RowKey::Source;
	if (row == "tone_curve") return RowKey::ToneCurve;
	if (row == "render") return RowKey::Render;
	if (row == "output") return RowKey::Output;
	if (row == "hlx_backend") return RowKey::HlxBackend;
	if (row == "helix_size") return RowKey::HelixSize;
	return RowKey::Count;
}

const char* NoticeTitle(const Fallback& f) {
	if (f.row == "hdr" && f.source == "kyty") return "HDR";
	if (f.row == "framegen_hud") return "Frame generation";
	if (f.row == "present_queue" || f.row == "present_priority") return "Frame pacing";
	return nullptr;
}

std::pair<bool, std::string> FallbackRunningValue(const Fallback& f) {
	const RowKey k = FallbackRow(f.row);
	switch (k) {
		case RowKey::Output: return f.value == "2160" ? std::pair {true, std::string()} : std::pair {false, std::string()}; // (4K is no line)
		case RowKey::FrameGen:
			if (f.value != kSwitchedOff && f.row != "framegen_cadence") return {};
			[[fallthrough]];
		case RowKey::Source:
		case RowKey::HelixSize:
		case RowKey::HlxBackend: return OptionIndex(k, f.value) >= 0 ? std::pair {true, f.value} : std::pair {false, std::string()};
		case RowKey::Render: {
			constexpr std::string_view kFixed = "fixed:";
			if (f.value == "game") return {true, f.value};
			if (!f.value.starts_with(kFixed)) return {};
			const int h = std::atoi(f.value.c_str() + kFixed.size());
			return h >= 144 && h <= 4320 ? std::pair {true, f.value} : std::pair {false, std::string()};
		}
		default: return {};
	}
}

} // namespace Picture::Control
