#include "graphics/picture/control/fallbacks.h"

#include <algorithm>
#include <cstdlib>

namespace Picture::Control {

std::vector<Fallback> ParseFallbacks(const char* v) {
	std::vector<Fallback> out;
	const std::string     all = v != nullptr ? v : "";
	size_t                at  = 0;
	while (at < all.size() && out.size() < kMaxFallbacks) {
		size_t end = all.find(';', at);
		if (end == std::string::npos) end = all.size();
		const std::string e = all.substr(at, end - at);
		at                  = end + 1;
		std::string f[5];
		size_t      n = 0, p = 0;
		for (; n < 5; n++) {
			const size_t q = e.find('|', p);
			f[n]           = e.substr(p, q == std::string::npos ? std::string::npos : q - p);
			if (q == std::string::npos) break;
			p = q + 1;
		}
		if ((n != 3 && (n != 4 || f[4] != "waits")) || f[0].empty() || f[1].empty() || f[2].empty() || f[0].size() > 32 || e.size() > 400) continue; // (exactly these fields)
		out.push_back({f[0], f[1], f[2], f[3], "start", n == 4});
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
std::string Capital(std::string text) {
	if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 'a' + 'A');
	return text;
}
} // namespace

std::string FallbackText(const Fallback& f) {
	const std::string asked = f.row == "upscaler" ? Capital(Said(f, f.asked)) : f.asked;
	if (!FallbackLasting(f)) return asked + (f.why.empty() ? std::string(" is starting.") : (f.running == "paused" ? " is paused: " : f.running == kFrameGenIdle ? " is idle: " : " is waiting: ") + f.why + ".");
	const std::string why = f.why.empty() ? std::string(".") : ": " + f.why + ".";
	if (f.row == "render" || f.row == "output") { // (a size does not "run")
		return Capital(f.running + " is used instead of " + f.asked + why); // ("the game's own size")
	}
	if (f.asked.empty()) return f.running + why;
	if (f.running == "Off") return asked + " isn't running" + why;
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
	return !f.waits && f.running != "paused" && f.running != kFrameGenIdle;
}

std::string UpscalerRunning(const Fallback& f) {
	return f.running == "Off" ? "no upscaler" : f.running;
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
	const bool instead = f.running != "paused" && f.running != "Off" && f.running != kFrameGenIdle;
	RowState   s;
	s.word  = FallbackLasting(f) ? "not running" : f.why.empty() ? "starting" : f.running == kFrameGenIdle ? kFrameGenIdle : "paused";
	s.below = Capital(instead ? Said(f, f.running) : f.why); // (the page's head has the whole sentence)
	return s;
}

std::vector<OverlayMark> OverlayMarks(const std::vector<Fallback>& all) {
	std::vector<OverlayMark> marks;
	if (const auto* f = FallbackOf(all, RowKey::FrameGen); f != nullptr) {
		if (!FallbackLasting(*f)) {
			const bool idle = f->running == kFrameGenIdle;
			marks.push_back({f->why.empty() ? "FG starting" : idle ? "FG idle" : "FG paused", !idle});
		} else if (f->running == "Off") {
			marks.push_back({"FG off"});
		} else {
			marks.push_back({f->running}); // (the other cadence, by its name)
		}
	}
	if (const auto* f = FallbackOf(all, RowKey::Upscaler); f != nullptr) {
		marks.push_back({f->running == "Off" ? "No upscaler" : f->running == OptionLabel(RowKey::Upscaler, 0) ? "Game's upscaler" : f->running});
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
	const auto starts = [&f](const char* p) { return f.running.rfind(p, 0) == 0; };
	switch (FallbackRow(f.row)) {
		case RowKey::Source: return starts("Standard") ? std::pair<bool, std::string> {true, "standard"} : std::pair<bool, std::string> {};
		case RowKey::Output: return starts("4K") ? std::pair<bool, std::string> {true, ""} : std::pair<bool, std::string> {};
		case RowKey::HelixSize: return starts("Half") ? std::pair<bool, std::string> {true, "half"} : std::pair<bool, std::string> {};
		case RowKey::HlxBackend: return starts("D3D12") ? std::pair<bool, std::string> {true, "d3d12"} : std::pair<bool, std::string> {};
		case RowKey::FrameGen:
			if (f.running == "Off") return {true, "off"};
			if (f.row != "framegen_cadence") return {};
			for (int i = 0; i < OptionCount(RowKey::FrameGen); i++) {
				if (f.running == OptionLabel(RowKey::FrameGen, i)) return {true, OptionValue(RowKey::FrameGen, i)};
			}
			return {};
		case RowKey::Render: {
			if (starts("the game's own size")) return {true, "game"};
			char*      end = nullptr;
			const long h   = std::strtol(f.running.c_str(), &end, 10);
			if (h >= 144 && h <= 4320 && end != nullptr && *end == 'p') return {true, "fixed:" + std::to_string(h)};
			return {};
		}
		default: return {};
	}
}

} // namespace Picture::Control
