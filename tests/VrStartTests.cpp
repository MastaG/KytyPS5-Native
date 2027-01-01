// Which start of a title has a headset, from the command line to the controllers: the real main.cpp, emulator.cpp and loadExec.cpp. This program
// starts itself as Kyty, up to where the controllers are set up: what they would find is printed there. LoadExec is real, too, and starts it again.
// What is not reached is left without a definition (nativeGpu.cmake). And how it is left: at the title's end and before its next program an app of KytyLink's is told,
// while the GPU still works.
#define main KytyMain
#include "main.cpp"
#undef main

#include "graphics/native_gpu/nativeOnly.h"
#include "graphics/presentation/vrInput.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "graphics/presentation/exitVideo.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/titleExit.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/window.h"
#include "libs/agc.h"
#include "libs/audio.h"
#include "libs/controller.h"
#include "libs/libs.h"
#include "libs/network.h"
#include "loader/additionalContent.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#define CHECK_RUN(expected, ...)                                                                                       \
	do {                                                                                                               \
		if (const auto got = Started(__VA_ARGS__); got != (expected)) {                                                \
			std::printf("VrStartTests.cpp:%d: failed: \"%s\"\n", __LINE__, got.c_str());                               \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

#define CHECK_ALL(x)                                                                                                   \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("VrStartTests.cpp:%d: failed: \"%s\"\n", __LINE__, g_all.c_str());                             \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static std::string g_title = "not told";
// What exit destroys.
static const struct Static {
	~Static() {
		std::puts("[what is static goes]");
		std::fflush(stdout);
	}
} g_static;
static bool        g_plugged = true;

// Reached before the controllers.
namespace Libs::LibKernel {
void Initialize() {}
namespace Memory {
void Initialize() {}
} // namespace Memory
namespace FileSystem {
void                  Initialize() {}
std::filesystem::path GetRealFilename(const std::string& name) {
	return std::filesystem::path(std::getenv("TEST_GAME")) / name.substr(6);
}
} // namespace FileSystem
} // namespace Libs::LibKernel
namespace Libs::Network {
void Initialize() {}
} // namespace Libs::Network
namespace Picture::Run {
void ReadTitleFiles() {}
void TakeQssr(const std::filesystem::path&) {}
void GameWillEnd() {
	std::puts("[the upscaler is to end]");
	std::fflush(stdout);
}
void GameEnds() {
	std::puts("[the upscaler ends]");
	std::fflush(stdout);
}
} // namespace Picture::Run
namespace Loader {
void SetTitleSupportsVr(bool supports) { g_title = supports ? "yes" : "no"; }
} // namespace Loader
namespace Libs::Vr {
void SwitchHeadset(bool on) { g_plugged = on; }
bool HeadsetSwitchedOn() { return g_plugged; }
bool HeadsetMayCome() { return std::getenv("TEST_NO_SOURCE") == nullptr; }
} // namespace Libs::Vr
namespace Libs::Graphics::NativeGpu {
void ApplyNativeDefaults() {}
void ShadowStopGpu(const char*) {
	std::puts("[the GPU stops]");
	std::fflush(stdout); // (neither exec nor quick_exit does it)
}
void EndWithReason(int, const std::string&, const std::string&, const std::string& note) {
	std::printf("LoadExec failed: %s\n", note.c_str());
	std::fflush(stdout);
	_exit(1);
}
} // namespace Libs::Graphics::NativeGpu
namespace Libs::Link {
bool On() {
	return false;
}
bool StopWithin(int ms, Ends how) {
	constexpr std::array HOW = {"is over", "goes on", "was left", "was ended from outside", "failed"};
	std::printf("[the app is told within %d ms: the title %s]\n", ms, HOW[static_cast<size_t>(how)]);
	std::fflush(stdout);
	return std::getenv("TEST_SLOW") == nullptr;
}
} // namespace Libs::Link

// From the controllers to the title's end.
namespace Libs::LibKernel::FileSystem {
void Mount(const std::filesystem::path&, const std::string&, bool) {}
void EmergencyShutdown() {}
} // namespace Libs::LibKernel::FileSystem
namespace Libs::Audio {
void Initialize() {}
} // namespace Libs::Audio
namespace Libs::Graphics {
void Initialize() {}
void EmergencyShutdown() { NativeGpu::ShadowStopGpu("exit"); }
void WindowRun() {
	for (const char* const name: {"TEST_EXIT", "TEST_EXIT_LATER"}) { // the title calls exit, before its first picture or after it
		if (const char* status = std::getenv(name); status != nullptr) {
			if (std::strcmp(name, "TEST_EXIT_LATER") == 0) {
				Vr::TitleDraws();
				Vr::g_title_drew_ms -= 61000;
			}
			std::exit(std::atoi(status));
		}
	}
	std::puts("[the window closes]");
}
bool UserLeft() { return std::getenv("TEST_LEFT") != nullptr; }
int  GameExitStatus() { return std::getenv("TEST_RESTART") != nullptr ? 75 : 0; }
} // namespace Libs::Graphics
namespace Loader {
bool SystemContentParamSfoGetString(const char*, std::string*) { return false; }
void SystemContentSetIconPath(const std::filesystem::path&) {}
void AddContentLoad(const std::filesystem::path&, const std::vector<AddContentEntry>&, const std::string&) {}
RuntimeLinker::RuntimeLinker()  = default;
RuntimeLinker::~RuntimeLinker() = default;
Program* RuntimeLinker::LoadProgram(const std::filesystem::path&) { return nullptr; }
void     RuntimeLinker::Execute(const std::vector<std::filesystem::path>&) {}
void     RuntimeLinker::Clear() {}
} // namespace Loader
namespace Libs {
void InitAll(Loader::SymbolDatabase*) {}
} // namespace Libs

// The controllers' turn. TEST_STEPS: for each further program of the title a letter: o, i: the player unplugs the headset, or plugs it in, before
// the title goes on with it; -: does neither. e, r: it ends.
namespace Libs::Controller {
void EmergencyShutdown() {}
int64_t SincePressMs() {
	const char* const since = std::getenv("TEST_PRESSED");
	return since != nullptr ? std::atoll(since) : -1;
}
void Initialize() {
	std::printf("[vr=%d plugged=%d title=%s]", Config::VrEnabled() ? 1 : 0, g_plugged ? 1 : 0, g_title.c_str());
	std::fflush(stdout);
	const std::string steps = std::getenv("TEST_STEPS");
	if (steps.empty()) {
		_exit(0);
	}
	if (steps[0] == 'e' || steps[0] == 'r') {
		return;
	}
	if (steps[0] != '-') {
		g_plugged = steps[0] == 'i';
	}
	setenv("TEST_STEPS", steps.c_str() + 1, 1);
	Emulator::LoadExec("/app0/second.bin", nullptr);
	std::printf("LoadExec came back\n");
	std::fflush(stdout);
	_exit(1);
}
} // namespace Libs::Controller

namespace {

std::filesystem::path g_dir;

// An executable that needs this module (VrSupportTests.cpp has all the kinds).
void Write(const char* name, const std::string& module) {
	const std::string names = '\0' + module + '\0';
	const Loader::Elf64_Dyn dyn[] = {{Loader::DT_OS_NEEDED_MODULE_1, {1}}, {Loader::DT_STRTAB, {0x4000}}, {Loader::DT_STRSZ, {names.size()}}, {Loader::DT_NULL, {0}}};
	Loader::Elf64_Ehdr  ehdr {};
	const unsigned char ident[] = {0x7f, 'E', 'L', 'F', Loader::ELFCLASS64, Loader::ELFDATA2LSB, Loader::EV_CURRENT, Loader::ELFOSABI_FREEBSD, 2};
	std::memcpy(ehdr.e_ident, ident, sizeof(ident));
	ehdr.e_type      = Loader::ET_DYNEXEC;
	ehdr.e_machine   = Loader::EM_X86_64;
	ehdr.e_version   = Loader::EV_CURRENT;
	ehdr.e_phoff     = sizeof(ehdr);
	ehdr.e_phentsize = sizeof(Loader::Elf64_Phdr);
	ehdr.e_phnum     = 2;
	Loader::Elf64_Phdr phdr[2] {};
	phdr[0].p_type   = Loader::PT_LOAD;
	phdr[0].p_offset = sizeof(ehdr) + sizeof(phdr);
	phdr[0].p_vaddr  = 0x4000;
	phdr[0].p_filesz = phdr[0].p_memsz = names.size();
	phdr[1].p_type                     = Loader::PT_DYNAMIC;
	phdr[1].p_offset                   = phdr[0].p_offset + names.size();
	phdr[1].p_filesz = phdr[1].p_memsz = sizeof(dyn);
	std::ofstream out(g_dir / name, std::ios::binary);
	out.write(reinterpret_cast<const char*>(&ehdr), sizeof(ehdr)).write(reinterpret_cast<const char*>(phdr), sizeof(phdr));
	out.write(names.data(), static_cast<std::streamsize>(names.size())).write(reinterpret_cast<const char*>(dyn), sizeof(dyn));
}

std::string g_all; // that the last start said

// What the controllers of each program of this start found.
std::string Started(const std::string& arguments, const char* steps = "") {
	const auto self    = std::filesystem::read_symlink("/proc/self/exe").string();
	const auto command = "cd '" + g_dir.string() + "' && TEST_GAME='" + g_dir.string() + "' TEST_STEPS='" + steps + "' '" + self + "' --game '" + g_dir.string() +
	                     "' --no-splash --printf-direction Silent " + arguments + " 2>&1";
	auto*       pipe = ::popen(command.c_str(), "r");
	std::string all;
	char        part[256];
	while (std::fgets(part, sizeof(part), pipe) != nullptr) {
		all += part;
	}
	const int   status = ::pclose(pipe);
	std::string found;
	g_all = all;
	for (size_t at = 0; (at = all.find("[vr=", at)) != std::string::npos; at++) {
		found += all.substr(at, all.find(']', at) + 1 - at);
	}
	return status == 0 ? found : all;
}

} // namespace

int main(int argc, char** argv) {
	if (argc > 1) {
		return Main(argc, argv);
	}
	g_dir = std::filesystem::temp_directory_path() / ("kyty-vrstart-" + std::to_string(::getpid()));
	std::filesystem::create_directories(g_dir);
	const std::string vr = "[vr=1 plugged=1 title=not told]", tv = "[vr=0 plugged=1 title=not told]";

	// It is decided before the controllers are set up.
	Write("eboot.bin", "libSceHmd2");
	Write("second.bin", "libScePad");
	CHECK_RUN(vr, "--vr-auto");
	CHECK_RUN(vr, "--vr");
	CHECK_RUN(tv, "");

	// The title goes on with an executable that does not name the headset's library.
	const std::string on = "[vr=1 plugged=1 title=yes]", out = "[vr=1 plugged=0 title=yes]";
	CHECK_RUN(vr + on, "--vr-auto", "-");
	CHECK_RUN(vr + on + on, "--vr-auto", "--");
	CHECK_RUN(vr + on, "--vr", "-");
	CHECK_RUN(tv + tv, "", "-");
	// Unplugged in the menu: it stays so, until it is plugged in again.
	CHECK_RUN(vr + out, "--vr-auto", "o");
	CHECK_RUN(vr + out + out, "--vr", "o-");
	CHECK_RUN(vr + out + on, "--vr-auto", "oi");
	CHECK_RUN(tv + tv, "", "o");
	// Nothing is there that a headset could come from: a start like one without VR.
	setenv("TEST_NO_SOURCE", "1", 1);
	CHECK_RUN(tv, "--vr-auto");
	CHECK_RUN(tv, "--vr");
	CHECK_RUN(tv + "[vr=0 plugged=1 title=yes]", "--vr-auto", "-"); // (the menu's row all the same)
	unsetenv("TEST_NO_SOURCE");

	// The other way round: a title that does not support VR gets none in the middle of it.
	Write("eboot.bin", "libScePad");
	Write("second.bin", "libSceHmd2");
	const std::string none = "[vr=0 plugged=1 title=no]";
	CHECK_RUN(tv, "--vr-auto");
	CHECK_RUN(tv + none, "--vr-auto", "-");
	CHECK_RUN(tv + tv, "", "-");
	CHECK_RUN(vr + "[vr=1 plugged=1 title=no]", "--vr", "-");

	// An app of KytyLink's hears of the title's end, and of its next program's start.
	const auto in_order = [](const std::vector<const char*>& words) {
		size_t at = 0;
		for (const char* word: words) {
			at = g_all.find(word, at);
			if (at == std::string::npos) {
				return false;
			}
			at++;
		}
		return true;
	};
	struct Way {
		const char*              steps;
		const char*              variable; // Exit game, Restart game, or the title's own end
		const char*              value;
		std::vector<const char*> words;
	};
	for (const auto& [steps, variable, value, words]: {Way {"e", "TEST_LEFT", "1", {"[vr=", "[the window closes]", "[the upscaler is to end]", "[the app is told within 1500 ms: the title was left]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"e", "TEST_NONE", "1", {"[vr=", "[the window closes]", "[the upscaler is to end]", "[the app is told within 1500 ms: the title was ended from outside]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"e", "TEST_EXIT", "0", {"[vr=", "[the upscaler is to end]", "[the app is told within 1500 ms: the title is over]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"e", "TEST_EXIT_LATER", "0", {"[vr=", "[the upscaler is to end]", "[the app is told within 1500 ms: the title is over]", "[the upscaler ends]", "[the GPU stops]", "[what is static goes]"}},
	                                                   Way {"e", "TEST_EXIT_LATER", "3", {"[vr=", "[the upscaler is to end]", "[the app is told within 1500 ms: the title failed]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"e", "TEST_EXIT", "3", {"[vr=", "[the upscaler is to end]", "[the app is told within 1500 ms: the title failed]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"r", "TEST_RESTART", "1", {"[vr=", "[the window closes]", "[the upscaler is to end]", "[the app is told within 1500 ms: the title goes on]", "[the upscaler ends]", "[the GPU stops]"}},
	                                                   Way {"-e", "TEST_LEFT", "1", {"[vr=", "[the upscaler is to end]", "[the app is told within 1500 ms: the title goes on]", "[the upscaler ends]", "[the GPU stops]", "[vr=", "[the window closes]", "[the upscaler is to end]", "[the app is told within 1500 ms: the title was left]", "[the upscaler ends]", "[the GPU stops]"}}}) {
		setenv(variable, value, 1);
		(void)Started("", steps);
		unsetenv(variable);
		if (!in_order(words)) {
			std::printf("VrStartTests.cpp:%d: failed: \"%s\"\n", __LINE__, g_all.c_str());
			std::fflush(stdout);
			_exit(1);
		}
	}

	// The title calls exit. The rule itself: through its logos, out of its own menu, nobody there, by Kyty's menu at any time, and an error.
	using Libs::Link::Ends;
	constexpr auto how_it_ended = [](int status, bool left, int64_t picture_ms, int64_t press_ms) { return Libs::Link::HowItEnded({status, left, picture_ms, press_ms}).how; };
	static_assert(how_it_ended(0, false, 8000, 500) == Ends::NotKnown && how_it_ended(0, false, 59999, 500) == Ends::NotKnown);
	static_assert(how_it_ended(0, false, 600000, 1500) == Ends::Quit && how_it_ended(0, false, 60000, 30000) == Ends::Quit);
	static_assert(how_it_ended(0, false, 600000, 30001) == Ends::NotKnown && how_it_ended(0, false, 600000, -1) == Ends::NotKnown);
	static_assert(how_it_ended(0, true, 3000, -1) == Ends::Quit && how_it_ended(0, true, -1, -1) == Ends::Quit);
	static_assert(how_it_ended(3, false, 600000, 1500) == Ends::Failed && how_it_ended(3, false, -1, -1) == Ends::Failed);
	static_assert(how_it_ended(0, false, -1, 500) == Ends::NotKnown);
	// And what it is given.
	struct Exit {
		const char *variable, *status, *pressed, *left, *how;
	};
	for (const auto& [variable, status, pressed, left, how]: {Exit {"TEST_EXIT_LATER", "0", "29000", nullptr, "was left"}, Exit {"TEST_EXIT_LATER", "0", "31000", nullptr, "is over"},
	                                                          Exit {"TEST_EXIT", "0", "100", nullptr, "is over"}, Exit {"TEST_EXIT_LATER", "3", "100", nullptr, "failed"}, Exit {"TEST_EXIT", "0", nullptr, "1", "was left"}}) {
		setenv(variable, status, 1);
		if (pressed != nullptr) setenv("TEST_PRESSED", pressed, 1);
		if (left != nullptr) setenv("TEST_LEFT", left, 1);
		(void)Started("", "e");
		for (const char* const name: {variable, "TEST_PRESSED", "TEST_LEFT"}) unsetenv(name);
		CHECK_ALL(g_all.find(std::string("the title ") + how + "]") != std::string::npos);
	}
	// KytyLink is not done in time: its threads go on, so nothing is destroyed under them, and the GPU stops all the same.
	setenv("TEST_SLOW", "1", 1);
	setenv("TEST_EXIT_LATER", "0", 1);
	(void)Started("", "e");
	CHECK_ALL(in_order({"[the upscaler is to end]", "[the app is told within", "[the upscaler ends]", "[the GPU stops]"}) && g_all.find("[what is static goes]") == std::string::npos);
	unsetenv("TEST_EXIT_LATER");
	unsetenv("TEST_SLOW");

	std::filesystem::remove_all(g_dir);
	std::puts("vr start tests passed");
	std::fflush(stdout);
	_exit(0);
}
