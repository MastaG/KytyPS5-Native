#include "graphics/picture/control/xefgSwitches.h"

#include <cstdlib>
#include <unistd.h>

namespace Picture::Control::Xefg {
namespace {

using Picture::FrameGen::Xefg::Settings;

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

bool Holds(const std::string& folder, bool (*readable)(const std::string& path)) {
	return !folder.empty() && readable(folder + "/libxess_fg.dll") && readable(folder + "/xefg-vulkan.bin");
}

} // namespace

Settings SettingsFrom(Environment env, bool (*readable)(const std::string& path)) {
	Settings          s;
	const std::string home = Text(env, "HOME");
	s.folder               = Text(env, "KYTY_XEFG_DIR");
	if (s.folder.empty()) {
		const std::string data  = Text(env, "XDG_DATA_HOME");
		const std::string share = data.starts_with('/') ? data : home + "/.local/share";
		for (const char* place: {"/KytyPS5-Native/xefg", "/PengVIn/deps/xefg"}) {
			if (!Holds(share + place, readable)) continue;
			s.folder = share + place;
			break;
		}
	}
	s.hud.on    = Text(env, "KYTY_XEFG_HUDLESS") != "0";
	s.own_queue = Text(env, "KYTY_XEFG_OWN_QUEUE") != "0";
	return s;
}

Settings ReadSettings() {
	return SettingsFrom(Process, Readable);
}

bool FilesThere() {
	return Holds(ReadSettings().folder, Readable);
}

bool OwnFolder() {
	return Text(Process, "KYTY_XEFG_DIR").empty();
}

} // namespace Picture::Control::Xefg
