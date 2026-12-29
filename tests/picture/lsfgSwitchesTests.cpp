// LSFG's environment switches and files (graphics/picture/control/lsfgSwitches.h): what each value means.
#include "graphics/picture/control/lsfgSwitches.h"
#include "picture/check.h"

#include <map>
#include <set>
#include <string>

namespace {
namespace Switches = Picture::Control::Lsfg;

std::map<std::string, std::string> g_env;
std::set<std::string>              g_files;

Picture::FrameGen::Lsfg::Settings Read(const std::map<std::string, std::string>& env) {
	g_env         = env;
	g_env["HOME"] = "/home/p";
	return Switches::SettingsFrom(
	    [](const char* name) {
		    const auto it = g_env.find(name);
		    return it == g_env.end() ? nullptr : it->second.c_str();
	    },
	    [](const std::string& path) { return g_files.contains(path); }, "/opt/kyty/");
}
} // namespace

PICTURE_TEST(LsfgSwitches) {
	auto s = Read({});
	CHECK(s.performance && s.flow == 0.5f && s.half && s.hud.on && !s.timing);
	s = Read({{"KYTY_FRAMEGEN_LSFG_PERF", "0"}, {"KYTY_FRAMEGEN_LSFG_FLOW", "0.75"}, {"KYTY_FRAMEGEN_LSFG_FP16", "0"}, {"KYTY_FRAMEGEN_LSFG_HUDLESS", "0"},
	          {"KYTY_FRAMEGEN_LSFG_TIMING", "1"}});
	CHECK(!s.performance && s.flow == 0.75f && !s.half && !s.hud.on && s.timing);
	for (const char* flow: {"", "0", "0.2", "1.5", "nan", "half"}) CHECK(Read({{"KYTY_FRAMEGEN_LSFG_FLOW", flow}}).flow == 0.5f);
}

PICTURE_TEST(LsfgFiles) {
	const std::string installed = "/home/p/.local/lib/kyty-lsfg/libkyty-lsfg.so", steam = "/home/p/.local/share/Steam/steamapps/common/Lossless Scaling/Lossless.dll";
	g_files = {};
	CHECK(Read({}).library.empty() && Read({}).dll.empty());
	g_files = {installed, "/home/p/Lossless.dll"};
	CHECK(Read({}).library == installed && Read({}).dll == "/home/p/Lossless.dll");
	g_files.insert({"/opt/kyty/libkyty-lsfg.so", steam});
	CHECK(Read({}).library == "/opt/kyty/libkyty-lsfg.so" && Read({}).dll == steam);
	const auto named = Read({{"KYTY_LSFG_LIB", "/a.so"}, {"KYTY_FRAMEGEN_LSFG_DLL", "/b.dll"}}); // there or not: the log then says which cannot be read
	CHECK(named.library == "/a.so" && named.dll == "/b.dll");
}
