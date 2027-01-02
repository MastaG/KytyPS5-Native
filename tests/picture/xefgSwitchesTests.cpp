#include "graphics/picture/control/xefgSwitches.h"

#include "picture/check.h"

#include <map>
#include <set>
#include <string>

namespace {

namespace Switches = Picture::Control::Xefg;

std::set<std::string>              g_files;
std::map<std::string, std::string> g_env;

Picture::FrameGen::Xefg::Settings Read(std::map<std::string, std::string> env) {
	env.insert({"HOME", "/home/p"});
	g_env = std::move(env);
	return Switches::SettingsFrom(
	    [](const char* name) -> const char* {
		    const auto found = g_env.find(name);
		    return found != g_env.end() ? found->second.c_str() : nullptr;
	    },
	    [](const std::string& path) { return g_files.contains(path); });
}

} // namespace

PICTURE_TEST(XefgSwitches) {
	const std::string own = "/home/p/.local/share/KytyPS5-Native/xefg", other = "/home/p/.local/share/PengVIn/deps/xefg";
	g_files.clear();
	CHECK(Read({}).folder.empty() && Read({}).hud.on && Read({}).own_queue);
	g_files = {other + "/libxess_fg.dll", other + "/xefg-vulkan.bin", own + "/libxess_fg.dll"};
	CHECK(Read({}).folder == other);
	g_files.insert(own + "/xefg-vulkan.bin");
	CHECK(Read({}).folder == own);
	g_files = {"/data/KytyPS5-Native/xefg/libxess_fg.dll", "/data/KytyPS5-Native/xefg/xefg-vulkan.bin"};
	CHECK(Read({}).folder.empty() && Read({{"XDG_DATA_HOME", "data"}}).folder.empty());
	CHECK(Read({{"XDG_DATA_HOME", "/data"}}).folder == "/data/KytyPS5-Native/xefg");
	const auto named = Read({{"KYTY_XEFG_DIR", "/x"}, {"KYTY_XEFG_HUDLESS", "0"}, {"KYTY_XEFG_OWN_QUEUE", "0"}});
	CHECK(named.folder == "/x" && !named.hud.on && !named.own_queue);
}
