// MAKO FG's environment switches (graphics/picture/control/makoSwitches.h): what each value means.
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/makoVariant.h"
#include "picture/check.h"

#include <cstdlib>
#include <map>
#include <set>
#include <string>

namespace {
namespace Switches = Picture::Control::Mako;

std::map<std::string, std::string> g_env;
std::set<std::string>              g_files;

const char* Env(const char* name) {
	const auto it = g_env.find(name);
	return it == g_env.end() ? nullptr : it->second.c_str();
}
std::string Folder() {
	return Switches::ModelFolder(Env, [](const std::string& path) { return g_files.contains(path); });
}
} // namespace

PICTURE_TEST(MakoRuntimeSettings) { // the switches are read once; the variant is asked each time
	namespace MV = Picture::Control::MakoVariant;
	setenv("KYTY_MAKO_FG_DUMP_FRAMES", "7", 1);
	CHECK(Switches::ReadRuntimeSettings().dump.frames == 7);
	setenv("KYTY_MAKO_FG_DUMP_FRAMES", "5", 1);
	CHECK(Switches::ReadRuntimeSettings().dump.frames == 7);
	unsetenv("KYTY_MAKO_FG_DUMP_FRAMES");
	CHECK(Switches::ReadRuntimeSettings().own_queue);
	const auto now = MV::Current();
	MV::SetCurrent(MV::Kind::Game);
	CHECK(!Switches::ReadRuntimeSettings().optical_flow && Switches::LocalSelected());
	MV::SetCurrent(MV::Kind::Flow);
	CHECK(Switches::ReadRuntimeSettings().optical_flow && Switches::ReadRuntimeSettings().optical_flow_asked);
	MV::SetCurrent(MV::Kind::Program);
	CHECK(!Switches::LocalSelected());
	MV::SetCurrent(now);
}

PICTURE_TEST(MakoSelectedAtTheStart) { // for the whole run, whatever becomes of the variable
	setenv("KYTY_FRAMEGEN", "mako_dynamic", 1);
	CHECK(Switches::Selected() && Switches::DynamicSelected());
	setenv("KYTY_FRAMEGEN", "off", 1);
	CHECK(Switches::Selected() && Switches::DynamicSelected());
	unsetenv("KYTY_FRAMEGEN");
}

PICTURE_TEST(MakoProgramSwitches) {
	g_env  = {};
	auto s = Switches::ProgramSettingsFrom(Env);
	CHECK(s.motion_period == 2 && s.flow_percent == 0 && !s.latency_log && !s.host_named);
	const auto period = [](const char* mode) {
		g_env = {{"KYTY_MAKO_FG_MODE", mode}};
		return Switches::ProgramSettingsFrom(Env).motion_period;
	};
	CHECK(period("quality") == 1 && period("balanced") == 2 && period("performance") == 3 && period("extra-performance") == 4 && period("typo") == 2);
	const auto flow = [](const char* percent) {
		g_env = {{"KYTY_MAKO_FG_FLOW", percent}};
		return Switches::ProgramSettingsFrom(Env).flow_percent;
	};
	CHECK(flow("25") == 25 && flow("100") == 100 && flow("24") == 0 && flow("101") == 0 && flow("x") == 0); // out of range: MAKO's default
	g_env = {{"KYTY_MAKO_FG_HOST", ""}, {"KYTY_MAKO_FG_LATENCY", "1"}};
	s     = Switches::ProgramSettingsFrom(Env);
	CHECK(!s.host_named && s.latency_log && s.patient); // an empty variable is an unset one
	g_env = {{"KYTY_MAKO_FG_PATIENCE", "0"}};
	CHECK(!Switches::ProgramSettingsFrom(Env).patient);
}

PICTURE_TEST(MakoOwnQueueSwitch) { // on unless it is 0
	const auto with = [](const char* value) {
		g_env = {{"KYTY_MAKO_FG_OWN_QUEUE", value}};
		return Switches::OwnQueueFrom(Env);
	};
	g_env = {};
	CHECK(Switches::OwnQueueFrom(Env) && with("1") && with("") && !with("0"));
}

PICTURE_TEST(MakoHudSwitches) {
	g_env  = {};
	auto s = Switches::HudSettingsFrom(Env);
	CHECK(s.on && s.scaled && !s.custom);
	CHECK(s.PasteLo(false) == 1.5f / 255 && s.PasteHi(false) == 3.0f / 255 && s.PasteLo(true) == 1.5f / 1023); // steps of the format
	for (const char* right: {"0.05,0.2", "0.05,0.2,0.01", "0.05,0.2,0"}) { // (with the third value it once had)
		g_env = {{"KYTY_MAKO_FG_HUD_MASK", "0"}, {"KYTY_MAKO_FG_HUD_DIFF", right}};
		s     = Switches::HudSettingsFrom(Env);
		CHECK(!s.on && s.custom && s.PasteLo(true) == 0.05f && s.PasteHi(false) == 0.2f);
	}
	g_env = {{"KYTY_MAKO_FG_HUDLESS_SCALE", "0"}};
	CHECK(Switches::HudSettingsFrom(Env).on && !Switches::HudSettingsFrom(Env).scaled);
	for (const char* wrong: {"0.2,0.05", "0.05", "-1,0.2", "x"}) {
		g_env = {{"KYTY_MAKO_FG_HUD_DIFF", wrong}};
		CHECK(!Switches::HudSettingsFrom(Env).custom);
	}
}

PICTURE_TEST(MakoDumpSwitches) {
	g_env  = {};
	auto s = Switches::DumpSettingsFrom(Env);
	CHECK(s.dir.empty() && s.frames == 3 && !s.holdout && s.at == std::vector<double> {90.0});
	g_env = {{"KYTY_MAKO_FG_DUMP", "/d"}, {"KYTY_MAKO_FG_DUMP_AT", "120,30.5,60"}, {"KYTY_MAKO_FG_DUMP_FRAMES", "99"}, {"KYTY_MAKO_FG_HOLDOUT", "1"}};
	s     = Switches::DumpSettingsFrom(Env);
	CHECK(s.dir == "/d" && s.frames == 12 && s.holdout && (s.at == std::vector<double> {30.5, 60, 120})); // rising, whatever the order
	g_env = {{"KYTY_MAKO_FG_DUMP_AT", "soon"}, {"KYTY_MAKO_FG_DUMP_FRAMES", "0"}};
	s     = Switches::DumpSettingsFrom(Env);
	CHECK(s.at == std::vector<double> {90.0} && s.frames == 1);
}

PICTURE_TEST(MakoModelFolder) {
	g_files = {};
	g_env   = {{"HOME", "/h"}, {"XDG_DATA_HOME", "/x"}, {"KYTY_MAKO_FG_HOST", "/opt/mako/mako-fg-host"}, {"KYTY_MAKO_FG_PACKAGE", "/p"}};
	CHECK(Folder() == "/p");
	g_env.erase("KYTY_MAKO_FG_PACKAGE");
	CHECK(Folder() == "/opt/mako/model"); // beside the program
	g_env["KYTY_MAKO_FG_HOST"] = "mako-fg-host";
	CHECK(Folder() == "model");
	g_env.erase("KYTY_MAKO_FG_HOST");
	const std::string model = "/x/KytyPS5-Native/mako-fg/model", program = "/x/KytyPS5-Native/mako-fg/program/model";
	CHECK(Folder() == model); // neither is there: the one the message should name
	g_files = {program + "/weights.bin"};
	CHECK(Folder() == program); // the downloaded program brings the same files
	g_files.insert(model + "/weights.bin");
	CHECK(Folder() == model);
	g_env["XDG_DATA_HOME"] = "not/absolute";
	CHECK(Folder() == "/h/.local/share/KytyPS5-Native/mako-fg/model");
	g_env = {};
	CHECK(Folder().empty());
}
