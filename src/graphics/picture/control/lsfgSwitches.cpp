#include "graphics/picture/control/lsfgSwitches.h"

#include "graphics/picture/control/optionValues.h"

#include <cstdlib>
#include <initializer_list>
#include <unistd.h>

namespace Picture::Control::Lsfg {
namespace {

using Picture::FrameGen::Lsfg::Settings;

const char* Process(const char* name) {
	return std::getenv(name);
}

std::string Text(Environment env, const char* name) {
	const char* v = env(name);
	return v != nullptr ? v : "";
}

bool Readable(const std::string& path) {
	return ::access(path.c_str(), R_OK) == 0;
}

// The one that is named, there or not; else the first that is there; else empty.
std::string File(const std::string& named, std::initializer_list<std::string> places, bool (*readable)(const std::string& path)) {
	if (!named.empty()) return named;
	for (const auto& p: places) {
		if (readable(p)) return p;
	}
	return {};
}

std::string EmulatorsFolder() {
	char          path[4096] {};
	const ssize_t n = ::readlink("/proc/self/exe", path, sizeof(path) - 1);
	std::string   s(path, n > 0 ? static_cast<size_t>(n) : 0);
	return s.substr(0, s.find_last_of('/') + 1);
}

} // namespace

Settings SettingsFrom(Environment env, bool (*readable)(const std::string& path), const std::string& beside) {
	Settings          s;
	const std::string home = Text(env, "HOME");
	s.library              = File(Text(env, "KYTY_LSFG_LIB"), {beside + "libkyty-lsfg.so", home + "/.local/lib/kyty-lsfg/libkyty-lsfg.so"}, readable);
	s.dll                  = File(Text(env, "KYTY_FRAMEGEN_LSFG_DLL"),
	                              {home + "/.local/share/Steam/steamapps/common/Lossless Scaling/Lossless.dll", home + "/Lossless.dll"}, readable);
	s.performance          = Text(env, "KYTY_FRAMEGEN_LSFG_PERF") != "0";
	s.half                 = Text(env, "KYTY_FRAMEGEN_LSFG_FP16") != "0";
	s.hud.on               = Text(env, "KYTY_FRAMEGEN_LSFG_HUDLESS") != "0";
	s.timing               = Text(env, "KYTY_FRAMEGEN_LSFG_TIMING") == "1";
	if (const float flow = std::strtof(Text(env, "KYTY_FRAMEGEN_LSFG_FLOW").c_str(), nullptr); flow >= 0.25F && flow <= 1.0F) s.flow = flow;
	return s;
}

Settings ReadSettings() {
	return SettingsFrom(Process, Readable, EmulatorsFolder());
}

bool Selected() {
	static const bool selected = FrameGenOfKey(Text(Process, "KYTY_FRAMEGEN")) == FrameGenMode::Lsfg;
	return selected;
}

bool FilesThere() {
	const auto s = ReadSettings();
	return Readable(s.library) && Readable(s.dll);
}

bool Offered() {
	static const bool offered = Selected() || FilesThere();
	return offered;
}

} // namespace Picture::Control::Lsfg
