#include "graphics/picture/control/makoSwitches.h"

#include "graphics/picture/control/makoVariant.h"
#include "graphics/picture/control/optionValues.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace Picture::Control::Mako {
namespace {

const char* Process(const char* name) {
	return std::getenv(name);
}

const char* Set(Environment env, const char* name) {
	const char* v = env(name);
	return v != nullptr && v[0] != '\0' ? v : nullptr;
}

bool Is(Environment env, const char* name, const char* value) {
	const char* v = Set(env, name);
	return v != nullptr && std::strcmp(v, value) == 0;
}

bool OnUnlessNot1(Environment env, const char* name) { // (anything but 1 turns it off)
	const char* v = Set(env, name);
	return v == nullptr || v[0] == '1';
}

bool Readable(const std::string& path) {
	return ::access(path.c_str(), R_OK) == 0;
}

FrameGenMode FrameGenAsked() {
	static const FrameGenMode asked = [] {
		const char* key = Set(Process, "KYTY_FRAMEGEN");
		return FrameGenOfKey(key != nullptr ? key : "");
	}();
	return asked;
}

} // namespace

bool Selected() {
	return IsMako(FrameGenAsked());
}

bool DynamicSelected() {
	return FrameGenAsked() == FrameGenMode::MakoDynamic;
}

bool LocalSelected() {
	return MakoVariant::Current() != MakoVariant::Kind::Program;
}

int PaceModeFrom(Environment env) {
	const char* v = Set(env, "KYTY_MAKO_FG_PACE");
	return v == nullptr ? 2 : v[0] == '0' ? 0 : v[0] == '1' ? 1 : 2;
}

int PaceMode() {
	static const int mode = [] {
		const int m = PaceModeFrom(Process);
		if (Selected()) {
			static const char* const what[] = {"the real frame at the next tick or flip",
			                                   "the real frame half an interval after the generated one is done",
			                                   "the real frame midway between the generated one and the next one's predicted time"};
			std::fprintf(stderr, "[MAKO FG] pacing: KYTY_MAKO_FG_PACE=%d (%s)\n", m, what[m]);
		}
		return m;
	}();
	return mode;
}

bool Paced() {
	return PaceMode() != 0;
}

bool PaceLeadFrom(Environment env) {
	return OnUnlessNot1(env, "KYTY_MAKO_FG_PACE_LEAD");
}

bool DrawAheadFrom(Environment env) {
	return OnUnlessNot1(env, "KYTY_MAKO_FG_DRAW_AHEAD");
}

bool PaceLead() {
	static const bool on = [] {
		const bool lead = PaceLeadFrom(Process);
		if (lead && Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame asked for early by its measured lateness (KYTY_MAKO_FG_PACE_LEAD; 0 turns it off)\n");
		}
		return lead;
	}();
	return on;
}

bool DrawAhead() {
	static const bool on = [] {
		const bool ahead = DrawAheadFrom(Process);
		if (ahead && Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame's swapchain image drawn ahead (KYTY_MAKO_FG_DRAW_AHEAD; 0 turns it off)\n");
		}
		return ahead;
	}();
	return on;
}

std::string PaceLogFile() {
	const char* path = Set(Process, "KYTY_MAKO_FG_PACE_LOG");
	return path != nullptr ? path : "";
}

Picture::FrameGen::Mako::ProgramSettings ProgramSettingsFrom(Environment env) {
	Picture::FrameGen::Mako::ProgramSettings s;
	s.host_named = Set(env, "KYTY_MAKO_FG_HOST") != nullptr;
	if (Is(env, "KYTY_MAKO_FG_MODE", "quality")) s.motion_period = 1;
	if (Is(env, "KYTY_MAKO_FG_MODE", "performance")) s.motion_period = 3;
	if (Is(env, "KYTY_MAKO_FG_MODE", "extra-performance")) s.motion_period = 4;
	if (const char* v = Set(env, "KYTY_MAKO_FG_FLOW")) {
		const int percent = std::atoi(v);
		s.flow_percent    = percent >= 25 && percent <= 100 ? percent : 0;
	}
	const char* latency = Set(env, "KYTY_MAKO_FG_LATENCY");
	s.latency_log       = latency != nullptr && latency[0] == '1';
	return s;
}

Picture::FrameGen::Mako::HudSettings HudSettingsFrom(Environment env) {
	Picture::FrameGen::Mako::HudSettings s;
	s.on = OnUnlessNot1(env, "KYTY_MAKO_FG_HUD_MASK");
	if (const char* v = Set(env, "KYTY_MAKO_FG_HUD_DIFF")) {
		float lo = 0, hi = 0;
		if (std::sscanf(v, "%f,%f", &lo, &hi) == 2 && lo >= 0 && hi > lo) {
			s.custom = true;
			s.lo     = lo;
			s.hi     = hi;
		}
	}
	return s;
}

Picture::FrameGen::Mako::DumpSettings DumpSettingsFrom(Environment env) {
	Picture::FrameGen::Mako::DumpSettings s;
	if (const char* v = Set(env, "KYTY_MAKO_FG_DUMP")) s.dir = v;
	if (const char* v = Set(env, "KYTY_MAKO_FG_DUMP_TRIGGER")) s.trigger = v;
	if (const char* v = Set(env, "KYTY_MAKO_FG_HOLDOUT")) s.holdout = v[0] == '1';
	if (const char* v = Set(env, "KYTY_MAKO_FG_DUMP_FRAMES")) s.frames = std::clamp(std::atoi(v), 1, 12);
	if (const char* v = Set(env, "KYTY_MAKO_FG_DUMP_AT")) {
		std::vector<double> at;
		while (*v != '\0') {
			char*        end = nullptr;
			const double t   = std::strtod(v, &end);
			if (end == v) break;
			at.push_back(t);
			v = *end == ',' ? end + 1 : end;
		}
		std::sort(at.begin(), at.end());
		if (!at.empty()) s.at = std::move(at);
	}
	return s;
}

std::string ModelFolder(Environment env, bool (*readable)(const std::string& path)) {
	if (const char* package = Set(env, "KYTY_MAKO_FG_PACKAGE")) return package;
	if (const char* host = Set(env, "KYTY_MAKO_FG_HOST")) {
		const std::string path = host;
		return path.substr(0, path.find_last_of('/') + 1) + "model";
	}
	std::string share;
	if (const char* x = Set(env, "XDG_DATA_HOME"); x != nullptr && x[0] == '/') {
		share = x;
	} else if (const char* home = Set(env, "HOME"); home != nullptr && home[0] == '/') {
		share = std::string(home) + "/.local/share";
	} else {
		return {};
	}
	const std::string model   = share + "/KytyPS5-Native/mako-fg/model";
	const std::string program = share + "/KytyPS5-Native/mako-fg/program/model";
	return !readable(model + "/weights.bin") && readable(program + "/weights.bin") ? program : model;
}

Picture::FrameGen::Mako::ProgramSettings ReadProgramSettings() {
	return ProgramSettingsFrom(Process);
}

Picture::FrameGen::Mako::RuntimeSettings ReadRuntimeSettings() {
	using Picture::FrameGen::Mako::RuntimeSettings;
	// (never freed: threads that run on while the process ends still ask)
	static const auto& kSwitches = *new RuntimeSettings {.model_dir = {}, .hud = HudSettingsFrom(Process), .dump = DumpSettingsFrom(Process)};
	RuntimeSettings    s         = kSwitches;
	s.model_dir                  = ModelFolder(Process, Readable);
	s.optical_flow               = MakoVariant::Current() == MakoVariant::Kind::Flow;
	// By name in the environment, or on the variant row during play.
	s.optical_flow_asked = MakoVariant::FlowNamed() || MakoVariant::Epoch().load(std::memory_order_relaxed) != 0;
	return s;
}

} // namespace Picture::Control::Mako
