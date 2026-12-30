#include "graphics/picture/control/fallbacks.h"

#include <algorithm>
#include <array>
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
std::string WhyText(const Cause& cause) {
	constexpr std::string_view kDetail = "{x}";
	std::string                text    = Catalog::kFallbackReasons[static_cast<size_t>(cause.code)].text;
	if (const auto at = text.find(kDetail); at != std::string::npos) text.replace(at, kDetail.size(), cause.detail);
	return text;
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
	return {.row = row, .asked = s.asked, .running = s.runs.name, .why = WhyText(s.why), .source = "kyty", .state = s.state, .keeps = s.keeps, .code = s.why.code, .value = s.runs.value};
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
		if (n != kFields || !(paused || f[4] == StateKey(FallbackState::Off))) continue; // (exactly these fields)
		if (f[0].empty() || f[1].empty() || f[2].empty() || f[0].size() > 32 || e.size() > 600) continue;
		out.push_back({.row = f[0], .asked = f[1], .running = f[2], .why = f[3], .source = "start", .state = paused ? FallbackState::Paused : FallbackState::Off,
		               .code = BecauseOf(f[6]), .value = f[5]});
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
	const std::string asked = f.row == "upscaler" ? Capital(Said(f, f.asked)) : f.asked;
	if (f.why.empty() && !FallbackLasting(f)) return asked + " is starting.";
	if (!FallbackLasting(f)) return asked + (f.state == FallbackState::NotNeeded ? " is idle: " : f.running.empty() ? " is paused: " : " is waiting: ") + f.why + ".";
	const std::string why = f.why.empty() ? std::string(".") : ": " + f.why + ".";
	if (f.row == "render" || f.row == "output") { // (a size does not "run")
		return Capital(f.running + " is used instead of " + f.asked + why); // ("the game's own size")
	}
	if (f.asked.empty()) return f.running + why;
	if (Nothing(f)) return asked + " isn't running" + why;
	return asked + " isn't running. Using " + Said(f, f.running) + " instead" + why;
}

std::vector<std::string> FallbackLines(const std::vector<Fallback>& all) {
	const bool               failed = std::any_of(all.begin(), all.end(), [](const Fallback& f) { return f.row == "framegen"; });
	std::vector<std::string> out;
	size_t                   more = 0;
	for (const auto& f: all) {
		if (failed && (f.row == "framegen_pause" || f.row == "framegen_inputs" || f.row == "framegen_room")) continue;
		if (out.size() < 2) {
			out.push_back(FallbackText(f));
		} else {
			more++;
		}
	}
	if (more > 0) out.push_back("And " + std::to_string(more) + " more.");
	return out;
}

bool FallbackLasting(const Fallback& f) {
	return f.state == FallbackState::Off;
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

RowState RowStateOf(const Fallback& f) {
	RowState s;
	switch (f.state) {
		case FallbackState::Off: s.word = "not running"; break;
		case FallbackState::Paused: s.word = "paused"; break;
		case FallbackState::NotNeeded: s.word = "idle"; break;
		case FallbackState::Starting: s.word = "starting"; break;
	}
	s.below = Capital(Nothing(f) ? f.why : Said(f, f.running)); // (the page's head has the whole sentence)
	return s;
}

std::vector<OverlayMark> OverlayMarks(const std::vector<Fallback>& all) {
	std::vector<OverlayMark> marks;
	if (const auto* f = FallbackOf(all, RowKey::FrameGen); f != nullptr) {
		if (!FallbackLasting(*f)) {
			const bool idle = f->state == FallbackState::NotNeeded;
			marks.push_back({f->state == FallbackState::Starting ? "FG starting" : idle ? "FG idle" : "FG paused", !idle, true});
		} else if (f->value == kSwitchedOff) {
			marks.push_back({"FG off", true, true});
		} else {
			marks.push_back({f->running}); // (the other cadence, by its name)
		}
	}
	if (const auto* f = FallbackOf(all, RowKey::Upscaler); f != nullptr) {
		marks.push_back({f->value == kSwitchedOff ? "No upscaler" : f->value == OptionValue(RowKey::Upscaler, 0) ? "Game's upscaler" : f->running});
	}
	return marks;
}

RowKey FallbackRow(const std::string& row) {
	if (row == "upscaler") return RowKey::Upscaler;
	if (row == "framegen" || row == "framegen_cadence" || row == "framegen_inputs" || row == "framegen_pause" || row == "framegen_room") return RowKey::FrameGen;
	if (row == "source") return RowKey::Source;
	if (row == "render") return RowKey::Render;
	if (row == "output") return RowKey::Output;
	if (row == "hlx_backend") return RowKey::HlxBackend;
	if (row == "helix_size") return RowKey::HelixSize;
	return RowKey::Count;
}

const char* NoticeTitle(const Fallback& f) {
	if (f.row == "hdr" && f.source == "kyty") return "HDR changed";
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
