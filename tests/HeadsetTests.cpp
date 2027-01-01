// The title's headset, wherever it comes from (graphics/presentation/headset.cpp, headsetSource.h): made-up sources that come and go beside each other, and what the
// title, its controllers and the menu are told meanwhile. And the source on this machine (openxrHeadset.cpp) up to where it would begin: whether a runtime of OpenXR's
// is asked at all, for which one is made up that says when it is loaded. That is the real loader. What is not reached is left without a definition (nativeGpu.cmake).
#include "graphics/presentation/headset.h"

#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "graphics/presentation/headsetAppLink.h"
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetSource.h"
#include "graphics/presentation/link/link.h"
#include "libs/controller.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("HeadsetTests.cpp:%d: failed: %s\n", __LINE__, #x);                                            \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static bool g_link_on = false, g_app_link = false;
static int  g_pad_steps = 0;

namespace Libs::Link {
bool                                On() { return g_link_on; }
static bool                         g_link_missing = false; // asked for, in a build without it (linkOff.cpp)
Vr::LinkStatus                      Status() {
    using Kind = Vr::LinkStatus::Kind;
    return g_link_on ? Vr::LinkStatus {Kind::Ready, {}} : g_link_missing ? Vr::LinkStatus {Kind::NotRunning, "Not in this build"} : Vr::LinkStatus {};
}
std::shared_ptr<Vr::HeadsetOverlay> Overlay() { return nullptr; }
} // namespace Libs::Link
namespace Libs::Vr {
namespace AppLink {
bool       Asked() { return g_app_link; }
void       SayLeftOut() {}
void       Start(Graphics::GraphicContext&) {}
void       Stop() {}
LinkStatus Status() { return {LinkStatus::Kind::Connected, "the old one"}; }
} // namespace AppLink
void StepHeadsetGamepad() { g_pad_steps++; }
} // namespace Libs::Vr
namespace Libs::Controller {
void PadPartsChanged() {}
} // namespace Libs::Controller

using namespace Libs;

namespace {

class Made final: public Vr::HeadsetSource {
public:
	int  pictures = 0, black = 0, flat = 0, nothing = 0, shaken = 0;
	bool tables = false;
	void Picture(Graphics::CommandBuffer&, Graphics::Presenter::Frame* frame, bool is_flat, const Vr::DrawnFor& drawn) override {
		pictures++;
		black += frame == nullptr ? 1 : 0;
		flat += is_flat ? 1 : 0;
		tables = drawn.tables != nullptr;
	}
	void NoPictures() override { nothing++; }
	void Shaken() override { shaken++; }
	int  recentred = 0;
	bool can_recentre = false;
	bool Recentre() override {
		recentred++;
		return can_recentre;
	}
};

void Say(bool worn, float x, bool left = true) {
	auto&           g = Vr::Shared();
	std::lock_guard lock(g.input_mutex);
	g.state_ms           = Vr::HeadsetNowMs();
	g.worn               = worn;
	g.head               = {.valid = true, .position = {x, 0, 0}};
	g.input[0].connected = left;
	g.hands_kind         = "touch_controller";
}

void SideBySide() {
	using enum Vr::HeadsetState;
	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	auto& command = *reinterpret_cast<Graphics::CommandBuffer*>(uintptr_t {16}); // (only handed on)
	auto& frame   = *reinterpret_cast<Graphics::Presenter::Frame*>(uintptr_t {16});
	Made  app, here;
	const Vr::HeadsetFacts app_facts {.name = "Steam Frame", .eye = {}, .says_worn = true, .vibrates = true, .spreads_out = true};
	const Vr::HeadsetFacts here_facts {.name = "", .eye = {1000, 1100}};

	// Nobody.
	CHECK(Vr::HeadsetNow() == Absent && !Vr::HeadsetThere() && Vr::HeadsetName().empty() && Vr::HeadsetEyeSize().width == 0 && !Vr::ReadHead().pose.valid && !Vr::ReadController(0).connected);
	Vr::ShowInHeadset(command, &frame, false);
	Vr::HeadsetShowsNothing();
	Vr::VibrateSound({}, {});
	CHECK(!Vr::AskToRecentre());
	Vr::HeadsetGone(app); // (that never came)
	auto revision = Vr::g_headset_revision.load();

	// One comes that says whether it is worn.
	CHECK(Vr::HeadsetCame(app, app_facts) && Vr::g_headset_revision != revision);
	CHECK(Vr::HeadsetThere() && Vr::HeadsetName() == "Steam Frame" && Vr::HeadsetVibrates() && Vr::HeadsetSpreadsOut() && Vr::HeadsetEyeSize().width == 0);
	Say(false, 1);
	CHECK(Vr::HeadsetNow() == NotWorn && !Vr::HeadsetWorn(app));
	CHECK(!Vr::AskToRecentre() && app.recentred == 0); // (nobody's head is in it)
	Say(true, 2);
	CHECK(!Vr::AskToRecentre() && app.recentred == 1); // (it cannot)
	app.can_recentre = true;
	CHECK(Vr::AskToRecentre() && app.recentred == 2);
	CHECK(Vr::HeadsetNow() == Worn && Vr::HeadsetWorn(app) && Vr::ReadHead().pose.position[0] == 2 && Vr::ReadController(0).connected && !Vr::ReadController(1).connected);
	Vr::PictureHead(Vr::ReadHead(), std::nullopt, std::shared_ptr<const Hmd2::SpreadTables>(reinterpret_cast<const Hmd2::SpreadTables*>(uintptr_t {16}), [](auto*) {}));
	CHECK(!Vr::TitleShowsInHeadset());
	Vr::ShowInHeadset(command, &frame, false);
	CHECK(app.pictures == 1 && app.tables && Vr::TitleShowsInHeadset());
	Vr::ShowInHeadset(command, nullptr, true); // (the next one has its own tables, or none)
	CHECK(Vr::TitleShowsInHeadset()); // (black between two scenes)
	CHECK(app.pictures == 2 && app.black == 1 && app.flat == 1 && !app.tables);
	Vr::VibrateHand(0, 1.0f);
	Vr::VibrateSound({0.5f, 100.0f}, {});
	CHECK(app.shaken == 1 && Vr::ControllersShake(app).left == 1.0f && Vr::ControllersShake(here).left == 0.0f);

	// A second one has to wait, and nothing of it counts.
	revision = Vr::g_headset_revision;
	CHECK(!Vr::HeadsetCame(here, here_facts) && !Vr::HeadsetWorn(here) && Vr::HeadsetName() == "Steam Frame" && Vr::g_headset_revision == revision);
	Vr::HeadsetGone(here);
	CHECK(Vr::HeadsetThere() && Vr::HeadsetCame(app, app_facts) && Vr::g_headset_revision == revision);

	// The player's switch: unplugged for the title, whoever has it.
	Vr::SwitchHeadset(false);
	Vr::ShowInHeadset(command, &frame, false);
	CHECK(Vr::HeadsetNow() == Absent && Vr::HeadsetThere() && app.nothing == 1 && app.pictures == 2);
	Vr::SwitchHeadset(true);
	CHECK(Vr::HeadsetNow() == Worn);

	// It says nothing any more: taken off, its controllers put down.
	{
		std::lock_guard lock(Vr::Shared().input_mutex);
		Vr::Shared().state_ms -= 1001;
	}
	CHECK(Vr::HeadsetNow() == NotWorn && !Vr::ReadController(0).connected && Vr::ReadHead().pose.valid);

	// It goes: unplugged, everything is let go, and the one that waited has the place. That one does not say whether it is worn.
	const int steps = g_pad_steps;
	Vr::HeadsetGone(app);
	CHECK(Vr::HeadsetNow() == Absent && Vr::HeadsetName().empty() && !Vr::ReadHead().pose.valid && !Vr::ReadController(0).connected && g_pad_steps == steps + 1);
	CHECK(Vr::Shared().hands_kind.empty()); // (the next one's controllers are not these)
	CHECK(Vr::HeadsetSpreadsOut()); // the title's pictures under way are still made as they were
	CHECK(Vr::HeadsetCame(here, here_facts) && !Vr::HeadsetCame(app, app_facts));
	CHECK(Vr::HeadsetNow() == Worn && Vr::HeadsetWorn(here) && Vr::HeadsetName() == "Headset" && !Vr::HeadsetSpreadsOut() && !Vr::HeadsetVibrates() && Vr::HeadsetEyeSize().height == 1100);
	CHECK(Vr::ControllersShake(here).left == 0.0f); // (not with what the title set for the one before)
	Vr::ShowInHeadset(command, &frame, false);
	CHECK(here.pictures == 1 && app.pictures == 2);

	// A title that is not in VR has none, whatever is connected.
	Config::SetVrEnabled(false);
	CHECK(Vr::HeadsetNow() == Absent && Vr::HeadsetThere());
	Vr::HeadsetGone(here);

	// The connection's row: KytyLink's, else that of the app before it.
	Config::SetVrEnabled(true);
	CHECK(Vr::GetLinkStatus().kind == Vr::LinkStatus::Kind::NotAsked);
	g_app_link = true;
	CHECK(Vr::GetLinkStatus().text == "the old one" && Vr::HeadsetMayCome());
	g_link_on = true;
	CHECK(Vr::GetLinkStatus().kind == Vr::LinkStatus::Kind::Ready && Vr::HeadsetMayCome());
	g_app_link = g_link_on = false;
	// A build without KytyLink says so, unless the app before it is there.
	Libs::Link::g_link_missing = true;
	CHECK(Vr::GetLinkStatus().text == "Not in this build");
	g_app_link = true;
	CHECK(Vr::GetLinkStatus().text == "the old one");
	g_app_link = Libs::Link::g_link_missing = false;
}

// The log's line for a player: the first press that the title gets, once for each time that a headset is there.
void FirstPress() {
	const auto lines = [](const auto& what) { // so many it writes; the log goes to stdout here
		std::fflush(stdout);
		FILE*     file = std::tmpfile();
		const int out  = ::dup(1);
		CHECK(file != nullptr && ::dup2(::fileno(file), 1) == 1);
		what();
		std::fflush(stdout);
		CHECK(::dup2(out, 1) == 1 && ::close(out) == 0);
		std::rewind(file);
		int  count = 0;
		char line[256];
		while (std::fgets(line, sizeof(line), file) != nullptr) {
			count += std::strstr(line, "as a pad (0x4)") != nullptr ? 1 : 0;
		}
		std::fclose(file);
		return count;
	};
	const auto press = [](uint32_t buttons) { return [buttons] { Vr::TitleGotPresses("a pad", buttons); }; };
	Made       app;
	for (int i = 0; i < 2; i++) { // it comes, and comes back
		CHECK(Vr::HeadsetCame(app, {.name = "one", .eye = {}}));
		CHECK(lines(press(0)) == 0 && lines(press(4)) == 1 && lines(press(4)) == 0 && lines(press(8)) == 0);
		Vr::HeadsetGone(app);
	}
}

int Threads() {
	int count = 0;
	for ([[maybe_unused]] const auto& one: std::filesystem::directory_iterator("/proc/self/task")) {
		count++;
	}
	return count;
}

// This program as a start of Kyty's: "by hand" with --vr, else what --vr-auto found. Says whether one may come, whether the title is in VR in the end, and how long it took.
int Start(const std::string& how) {
	Config::ConfigOptions options;
	options.vr_enabled = how == "hand";
	Config::Load(options);
	const bool may = Vr::HeadsetMayCome();
	Config::SetVrEnabled(may); // (emulator.cpp, StartVr)
	const auto before = std::chrono::steady_clock::now();
	Vr::HeadsetInit();
	const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
	std::vector<const char*> extensions;
	Vr::HeadsetExtensions(extensions, {}, false);
	std::printf("may come %d, in vr %d, threads %d, extensions %zu, %.2f ms\n", may ? 1 : 0, Config::VrEnabled() ? 1 : 0, Threads(), extensions.size(), ms);
	std::fflush(stdout);
	_exit(0);
}

void ARuntimeHere(const std::filesystem::path& self) {
	const auto dir = std::filesystem::temp_directory_path() / ("kyty-headset-" + std::to_string(getpid()));
	std::filesystem::create_directories(dir);
	std::ofstream(dir / "runtime.json") << "{\"file_format_version\": \"1.0.0\", \"runtime\": {\"name\": \"made up\", \"library_path\": \"" << (self.parent_path() / "libheadset_made_up_runtime.so").string() << "\"}}";
	const auto start = [&](const char* environment, const char* how, bool installed) {
		std::filesystem::remove(dir / "loaded");
		const auto  command = "HOME='" + dir.string() + "' XDG_CONFIG_DIRS='" + dir.string() + "' TEST_LOADED='" + (dir / "loaded").string() + "' XR_RUNTIME_JSON='" +
		                     (dir / (installed ? "runtime.json" : "none.json")).string() + "' " + environment + " '" + self.string() + "' " + how + " 2>/dev/null";
		std::string said;
		auto*       pipe = ::popen(command.c_str(), "r");
		char        part[256];
		while (std::fgets(part, sizeof(part), pipe) != nullptr) {
			said += part;
		}
		CHECK(::pclose(pipe) == 0 && said.find("may come") != std::string::npos);
		said.erase(0, said.find("may come")); // (before that the log's words)
		std::printf("%s %s, %s: %s", environment, how, installed ? "a runtime" : "none installed", said.c_str());
		return said.substr(0, said.rfind(',')) + (std::filesystem::exists(dir / "loaded") ? ", asked" : ", not asked");
	};
	const std::string nothing = "may come 0, in vr 0, threads 1, extensions 0, not asked";
	// A title that knows VR, and nothing else was set: whatever is installed here is not touched.
	CHECK(start("", "auto", true) == nothing);
	CHECK(start("", "auto", false) == nothing);
	CHECK(start("KYTY_OPENXR=0", "hand", true) == nothing);
	// Asked for: the runtime is loaded. This one has no headset, and the title runs without VR.
	CHECK(start("", "hand", true) == "may come 1, in vr 0, threads 1, extensions 0, asked");
	CHECK(start("KYTY_OPENXR=1", "auto", true) == "may come 1, in vr 0, threads 1, extensions 0, asked");
	CHECK(start("", "hand", false) == "may come 1, in vr 0, threads 1, extensions 0, not asked");
	// With a link that was asked for --vr means that one, as before.
	CHECK(start("TEST_LINK=1", "hand", true) == "may come 1, in vr 1, threads 1, extensions 0, not asked");
	std::filesystem::remove_all(dir);
}

} // namespace

int main(int argc, char** argv) {
	Config::Initialize();
	if (argc > 1) {
		g_link_on = std::getenv("TEST_LINK") != nullptr;
		return Start(argv[1]);
	}
	SideBySide();
	FirstPress();
	ARuntimeHere(std::filesystem::read_symlink("/proc/self/exe"));
	std::puts("headset tests passed");
	std::fflush(stdout);
	_exit(0);
}
