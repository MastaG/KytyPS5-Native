#include "graphics/picture/control/helixSwitches.h"

#include "graphics/picture/upscale/helperProcess.h"

#include <atomic>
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

std::string LibraryAt(const std::string& home, bool full) {
	return home + (full ? "/dlls/hlx-fg-full" : "/dlls/hlx-fg") + "/nvngx_dlssg.dll";
}
struct Size {
	std::atomic<bool>     full {Value("KYTY_HELIXSR_FG_SIZE") == "full"};
	std::atomic<uint32_t> epoch {0};
};
Size& Now() {
	static Size now;
	return now;
}

} // namespace

bool HelixFullSize() {
	return Now().full.load(std::memory_order_relaxed);
}
void SetHelixFullSize(bool full) {
	if (Now().full.exchange(full, std::memory_order_relaxed) != full) Now().epoch.fetch_add(1, std::memory_order_relaxed);
}
uint32_t HelixSizeEpoch() {
	return Now().epoch.load(std::memory_order_relaxed);
}
Picture::FrameGen::Trouble HelixMissing() {
	using Picture::FrameGen::Trouble;
	if (HelixFrameGenThere()) return Trouble::None;
	return Value("KYTY_HLX_MISSING") == "missing:proton" ? Trouble::NoProton : Trouble::NoFiles; // (the run script's word for what the helper lacks)
}
bool HelixFullSizeThere() {
	return Readable(LibraryAt(Value("KYTY_HLX_HOME"), true));
}

bool HelixOneCopy() {
	static const bool one = Value("KYTY_HLX_FG_ONE_COPY") != "0";
	return one;
}

bool HelixFrameGenThere() {
	const std::string home = Value("KYTY_HLX_HOME");
	return !home.empty() && !Value("KYTY_HLX_PROTON").empty() && Readable(Upscale::HelperProgram(home)) && Readable(LibraryAt(home, false));
}

Picture::FrameGen::Helix::Settings ReadHelixSettings(const std::vector<std::string>& environment) {
	Picture::FrameGen::Helix::Settings s;
	const std::string home = Value("KYTY_HLX_HOME"), proton = Value("KYTY_HLX_PROTON");
	const bool        full    = HelixFullSize() && HelixFullSizeThere(); // (else half: the caller says so)
	const std::string library = LibraryAt(home, full);
	if (home.empty() || proton.empty() || !Readable(Upscale::HelperProgram(home))) {
		s.missing = "the helper that runs it is not set up";
		return s;
	}
	if (!Readable(library)) {
		s.missing = "HelixSR's frame generation is not there (" + library + ")";
		return s;
	}
	s.full                = full;
	s.patient             = Value("KYTY_HLX_FG_PATIENCE") != "0";
	const std::string pid = std::to_string(getpid()), run = Value("XDG_RUNTIME_DIR");
	s.socket              = (run.empty() ? "/tmp" : run) + "/kyty-hlx-fg-" + pid + ".sock";
	s.log                 = home + "/logs/hlx_framegen-" + pid + ".log";
	s.command             = Upscale::HelperCommand(home, proton);
	s.command.insert(s.command.end(), {"--framegen", Upscale::WinePath(library)});
	s.one_copy    = HelixOneCopy();
	std::vector<std::string> own {"KYTY_HLX_FG_SOCKET=" + s.socket};
	if (s.one_copy) own.emplace_back("HELIXSR_FG_MEMORY=video"); // (the library's own setting)
	s.environment = Upscale::HelperEnvironment(home, environment, std::move(own));
	return s;
}

} // namespace Picture::Control
