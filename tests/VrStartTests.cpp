// Which start of a title has a headset, from the command line to the controllers: the real main.cpp, emulator.cpp and loadExec.cpp. This program
// starts itself as Kyty, up to where the controllers are set up: what they would find is printed there. LoadExec is real, too, and starts it again.
// What is not reached is left without a definition (nativeGpu.cmake).
#define main KytyMain
#include "main.cpp"
#undef main

#include "graphics/native_gpu/nativeOnly.h"
#include "graphics/presentation/gameMenuPlan.h"
#include "graphics/presentation/vrInput.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "libs/controller.h"
#include "libs/network.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>

#define CHECK_RUN(expected, ...)                                                                                       \
	do {                                                                                                               \
		if (const auto got = Started(__VA_ARGS__); got != (expected)) {                                                \
			std::printf("VrStartTests.cpp:%d: failed: \"%s\"\n", __LINE__, got.c_str());                               \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static std::string g_title = "not told";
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
} // namespace Picture::Run
namespace Loader {
void SetTitleSupportsVr(bool supports) { g_title = supports ? "yes" : "no"; }
} // namespace Loader
namespace Libs::Vr {
void OpenXrSwitch(bool on) { g_plugged = on; }
bool OpenXrSwitchedOn() { return g_plugged; }
} // namespace Libs::Vr
namespace Libs::Graphics {
static bool g_plan_stopped = false;
void StopGameMenuPlan() noexcept { g_plan_stopped = true; }
} // namespace Libs::Graphics
namespace Libs::Graphics::NativeGpu {
void ApplyNativeDefaults() {}
void ShadowStopGpu(const char*) {
	if (!g_plan_stopped) _exit(1);
}
void EndWithReason(int, const std::string&, const std::string&, const std::string& note) {
	std::printf("LoadExec failed: %s\n", note.c_str());
	std::fflush(stdout);
	_exit(1);
}
} // namespace Libs::Graphics::NativeGpu

// The controllers' turn. TEST_STEPS: for each further program of the title a letter: o, i: the player unplugs the headset, or plugs it in, before
// the title goes on with it; -: does neither.
namespace Libs::Controller {
void Initialize() {
	std::printf("[vr=%d plugged=%d title=%s]", Config::VrEnabled() ? 1 : 0, g_plugged ? 1 : 0, g_title.c_str());
	std::fflush(stdout);
	const std::string steps = std::getenv("TEST_STEPS");
	if (steps.empty()) {
		_exit(0);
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

// What the controllers of each program of this start found.
std::string Started(const std::string& arguments, const char* steps = "") {
	const auto self    = std::filesystem::read_symlink("/proc/self/exe").string();
	const auto command = "TEST_GAME='" + g_dir.string() + "' TEST_STEPS='" + steps + "' '" + self + "' --game '" + g_dir.string() +
	                     "' --no-splash --printf-direction Silent " + arguments + " 2>&1";
	auto*       pipe = ::popen(command.c_str(), "r");
	std::string all;
	char        part[256];
	while (std::fgets(part, sizeof(part), pipe) != nullptr) {
		all += part;
	}
	const int   status = ::pclose(pipe);
	std::string found;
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

	// The other way round: a title that does not support VR gets none in the middle of it.
	Write("eboot.bin", "libScePad");
	Write("second.bin", "libSceHmd2");
	const std::string none = "[vr=0 plugged=1 title=no]";
	CHECK_RUN(tv, "--vr-auto");
	CHECK_RUN(tv + none, "--vr-auto", "-");
	CHECK_RUN(tv + tv, "", "-");
	CHECK_RUN(vr + "[vr=1 plugged=1 title=no]", "--vr", "-");

	std::filesystem::remove_all(g_dir);
	std::puts("vr start tests passed");
	std::fflush(stdout);
	_exit(0);
}
