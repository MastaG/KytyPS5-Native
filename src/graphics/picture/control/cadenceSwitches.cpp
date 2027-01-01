#include "graphics/picture/control/cadenceSwitches.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace Picture::Control {

bool DynamicClockSmoothFrom(const char* value) {
	return value == nullptr || std::strcmp(value, "tick") != 0;
}

bool DynamicClockSmooth() {
	static const bool smooth = [] {
		const bool s = DynamicClockSmoothFrom(std::getenv("KYTY_FRAMEGEN_DYNAMIC_CLOCK"));
		if (!s) std::fprintf(stderr, "[frame generation] dynamic: the whole-tick content clock (KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick; unset: smooth)\n");
		return s;
	}();
	return smooth;
}

bool DynamicEveryRealFrom(const char* value) {
	return value == nullptr || value[0] != '0';
}

bool DynamicEveryReal() {
	static const bool every = [] {
		const bool e = DynamicEveryRealFrom(std::getenv("KYTY_FRAMEGEN_DYNAMIC_REAL"));
		if (!e) std::fprintf(stderr, "[frame generation] dynamic: real frames only close to their time (KYTY_FRAMEGEN_DYNAMIC_REAL=0; unset: every one is shown)\n");
		return e;
	}();
	return every;
}

namespace {

const PaceVariables& Pace() {
	static const PaceVariables pace = [] {
		const PaceVariables p = PaceVariablesFrom([](const char* name) -> const char* { return std::getenv(name); });
		if (!p.former.empty()) {
			std::fprintf(stderr, "[frame generation] pacing: former names are set:%s. They are called KYTY_FRAMEGEN_... now, and hold for every generator\n", p.former.c_str());
		}
		const auto& s = p.settings;
		if (s != FrameGen::PaceSettings {}) {
			std::fprintf(stderr, "[frame generation] pacing of 2x: KYTY_FRAMEGEN_PACE=%d, _PACE_LEAD=%d, _DRAW_AHEAD=%d, _HOLD=%d (unset: 2, 1, 1, 1)\n",
			             static_cast<int>(s.mode), s.lead ? 1 : 0, s.draw_ahead ? 1 : 0, s.hold ? 1 : 0);
		}
		return p;
	}();
	return pace;
}

} // namespace

PaceVariables PaceVariablesFrom(const char* (*env)(const char* name)) {
	PaceVariables p;
	const auto    set  = [env](const std::string& name) {
		const char* v = env(name.c_str());
		return v != nullptr && v[0] != '\0' ? v : nullptr;
	};
	const auto read = [&](const char* name) -> const char* {
		if (const char* v = set(std::string("KYTY_FRAMEGEN_") + name)) return v;
		const std::string former = std::string("KYTY_MAKO_FG_") + name;
		const char*       v      = set(former);
		if (v != nullptr) p.former += " " + former;
		return v;
	};
	const auto on_unless_not_1 = [&](const char* name) { // (anything but 1 turns it off)
		const char* v = read(name);
		return v == nullptr || v[0] == '1';
	};
	if (const char* v = read("PACE")) {
		p.settings.mode = v[0] == '0' ? FrameGen::PaceMode::Off : v[0] == '1' ? FrameGen::PaceMode::Halfway : FrameGen::PaceMode::Midway;
	}
	p.settings.lead       = on_unless_not_1("PACE_LEAD");
	p.settings.draw_ahead = on_unless_not_1("DRAW_AHEAD");
	if (const char* v = set("KYTY_FRAMEGEN_HOLD")) p.settings.hold = v[0] != '0'; // (it has no former name)
	if (const char* v = read("PACE_LOG")) p.log_file = v;
	if (const char* v = set("KYTY_FKAT")) p.fkat = v[0] == '1';
	if (const char* v = set("KYTY_FKAT_PASS")) p.fkat_pass = v[0] == '1';
	return p;
}

FrameGen::PaceSettings ReadPaceSettings() {
	return Pace().settings;
}

std::string PaceLogFile() {
	static const std::string file = [] {
		if (!Pace().log_file.empty() || !Pace().fkat) return Pace().log_file;
		std::error_code none;
		return FkatFileBeside(std::filesystem::read_symlink("/proc/self/fd/2", none).string());
	}();
	return file;
}

FrameGen::PaceLog& ThePaceLog() {
	static auto* const log = [] {
		auto* const l = new FrameGen::PaceLog(PaceLogFile(), Pace().fkat ? FrameGen::PaceLog::kFkatLines : FrameGen::PaceLog::kLines);
		if (l->Wanted()) l->KeepToTheEnd();
		return l;
	}();
	return *log;
}

bool FkatAsked() {
	return Pace().fkat;
}

bool FkatByPass() {
	return Pace().fkat_pass;
}

std::string FkatFileBeside(const std::string& log) {
	std::error_code       none;
	std::filesystem::path path(log);
	if (path.empty() || !std::filesystem::is_regular_file(path, none)) return {};
	return path.replace_extension(".fkat.txt").string();
}

} // namespace Picture::Control
