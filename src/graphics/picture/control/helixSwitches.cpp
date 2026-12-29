#include "graphics/picture/control/helixSwitches.h"

#include "graphics/picture/upscale/helperProcess.h"

#include <cstdlib>
#include <unistd.h>

namespace Picture::Control {
namespace {

std::string Value(const char* name) {
	const char* v = std::getenv(name);
	return v != nullptr ? v : "";
}
bool Readable(const std::string& path) {
	return ::access(path.c_str(), R_OK) == 0;
}

} // namespace

bool HelixFrameGenAsked() {
	static const bool asked = Value("KYTY_FRAMEGEN_HELIXSR") == "1";
	return asked;
}

Picture::FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>& environment) {
	Picture::FrameGen::Helix::Settings s;
	const std::string home = Value("KYTY_HLX_HOME"), proton = Value("KYTY_HLX_PROTON"), library = home + "/dlls/hlx-fg/nvngx_dlssg.dll";
	if (home.empty() || proton.empty() || !Readable(Upscale::HelperProgram(home))) {
		s.missing = "the helper that runs it is not set up";
		return s;
	}
	if (!Readable(library)) {
		s.missing = "HelixSR's frame generation is not there (" + library + ")";
		return s;
	}
	const std::string pid = std::to_string(getpid()), run = Value("XDG_RUNTIME_DIR");
	s.socket              = (run.empty() ? "/tmp" : run) + "/kyty-hlx-fg-" + pid + ".sock";
	s.log                 = home + "/logs/hlx_framegen-" + pid + ".log";
	s.command             = Upscale::HelperCommand(home, proton);
	s.command.insert(s.command.end(), {"--framegen", Upscale::WinePath(library)});
	s.environment = Upscale::HelperEnvironment(home, environment, {"KYTY_HLX_FG_SOCKET=" + s.socket});
	return s;
}

} // namespace Picture::Control
