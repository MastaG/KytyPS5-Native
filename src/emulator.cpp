#include "emulator.h"

#include "common/abi.h"
#include "common/appOverlay.h"
#include "common/archive.h"
#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/singleton.h"
#include "common/stringUtils.h"
#include "common/subsystems.h"
#include "common/systemInfo.h"
#include "common/threads.h"
#include "graphics/native_gpu/libraryCall.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/exitVideo.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/titleExit.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/vrInput.h"
#include "graphics/presentation/window.h"
#include "graphics/shader/shader.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "kytyGitVersion.h"
#include "libs/agc.h"
#include "libs/audio.h"
#include "libs/controller.h"
#include "libs/libs.h"
#include "libs/network.h"
#include "loader/additionalContent.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"
#include "loader/vrSupport.h"
#include "profileCounts.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace Emulator {

static void PrintSystemInfo() {
	const Common::SystemInfo info = Common::GetSystemInfo();

#if defined(__APPLE__)
	static constexpr auto platform_name = "macOS";
#elif KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	static constexpr auto platform_name = "Windows";
#elif KYTY_PLATFORM == KYTY_PLATFORM_LINUX
	static constexpr auto platform_name = "Linux";
#else
	static constexpr auto platform_name = "Unknown";
#endif

	LOGF("Build\n"
	     "  version: %s\n\n"
	     "Host\n"
	     "  os:      %s\n"
	     "  cpu:     %s\n"
	     "  threads: %u\n\n",
	     KYTY_BUILD_LABEL, platform_name, info.ProcessorName.c_str(),
	     std::thread::hardware_concurrency());
}

static void KytyClose() {
	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();

	rt->Clear();

	LOGF("done!\n");

	Common::Subsystems::EmergencyShutdownActive();
}

// The title has called exit: on the thread that did, before KytyClose.
static void TitleExits(int status, void* /*context*/) {
	const auto [how, because] = Libs::Link::HowItEnded({status, Libs::Graphics::UserLeft(), Libs::Vr::SinceFirstPictureMs(), Libs::Controller::SincePressMs()});
	Log::WriteToConsoleAndLog(fmt::format("The title has ended itself (status {}): {}, for {}\n", status, how == Libs::Link::Ends::Quit ? "its player's wish" : "not known as its player's wish", because));
	NativeUpscaler::GameWillEnd(); // (its two seconds and those of the next line run at the same time: a player waits for both)
	const bool stopped = Libs::Link::StopWithin(Libs::Link::LEAVE_MS, how);
	NativeUpscaler::GameEnds();
	if (stopped) {
		return;
	}
	// Its threads still run, and use what exit destroys next: who plays with which pad, the app's screen, the lenses. So nothing is destroyed.
	KytyClose();
	std::fflush(nullptr);
	std::_Exit(status);
}

static void MountOrCreateDir(const std::filesystem::path& dir, const std::string& point) {
	if (!Common::File::IsDirectoryExisting(dir)) {
		Common::File::CreateDirectories(dir);
	}

	EXIT_NOT_IMPLEMENTED(!Common::File::IsDirectoryExisting(dir));

	Libs::LibKernel::FileSystem::Mount(dir, point);
	auto dir_text = Common::PathToString(dir);
	LOGF("Mounted %s -> %s\n", point.c_str(), dir_text.c_str());
}

static void MountSandboxDirs() {
	std::string title_id;
	if (!Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) {
		title_id = "UNKNOWN";
	}

	MountOrCreateDir("_DownloadData/" + title_id, "/download0");
	MountOrCreateDir("_TempData/" + title_id, "/temp0");
	MountOrCreateDir("_TempData/" + title_id, "/temp");

	// KYTY_DATA_MOUNT=1 (off by default): a writable per-title /data in _Data/<TITLE_ID>, also reachable as
	// /SYSTEM_ROOT/data, the console's full path for it. GT7's offline patch (gt7patcher offline_mode) writes and
	// reads its Used/Legend dealership list at /SYSTEM_ROOT/data/gt7offline/shop_catalog_1710.json; without a
	// mount the open fails and the store shows a loading error. A homebrew /data mount is left as it is.
	if (const char* v = std::getenv("KYTY_DATA_MOUNT"); v != nullptr && v[0] == '1') {
		if (Libs::LibKernel::FileSystem::GetRealFilename("/data").empty()) {
			MountOrCreateDir("_Data/" + title_id, "/data");
			MountOrCreateDir("_Data/" + title_id, "/SYSTEM_ROOT/data");
		}
	}

	// KYTY_DEVLOG=1 (off by default): /devlog/app, where a title built with its logs on writes them (PPSA07631, PPSA01341 name it), as the
	// folder _DevLog/<TITLE_ID>, emptied at every start and bounded (FileSystem::MountDevLog). Without it the title's open fails, which some
	// may not expect. Off because a title that finds the folder starts to write to it: disk traffic while the game streams.
	if (const char* v = std::getenv("KYTY_DEVLOG"); v != nullptr && v[0] == '1') {
		// The folder is deleted first: the ID must be a plain name.
		const bool plain = std::ranges::all_of(title_id, [](char c) {
			return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-';
		});
		const std::string folder = "_DevLog/" + title_id;
		const bool        done   = plain && Libs::LibKernel::FileSystem::MountDevLog(folder);
		Log::WriteToConsoleAndLog(done ? fmt::format("KYTY_DEVLOG: /devlog/app is {}, emptied, at most {} MiB written in this run\n", folder,
		                                             Libs::LibKernel::FileSystem::DevLogMaxBytes >> 20u)
		                               : fmt::format("KYTY_DEVLOG: no /devlog/app: {} cannot be used\n", folder));
	}
}

// The app overlay (KYTY_APP0_OVERLAY, on by default, =0 turns it off): files in the folder <TITLE_ID>.overlay beside
// the game's folder or archive are used at /app0 in place of the game's files of the same path, and files only there
// are added (FileSystem::MountOverlay: scanned once, at most OverlayMaxEntries entries, read-only). The game itself
// stays as dumped: a patched eboot.bin or module lies beside an archive made straight from the package instead of in
// a repacked one. The loader takes eboot.bin and the modules through /app0, so it gets the overlay's too, and the
// emulator's own reads of sce_sys (param.json, splash pictures, icon: Run below) take the overlay's file first.
// Every file used is logged; a game without the folder gets no line unless the switch was set to 1.
// Not covered: /hostapp; hiding a file the game has.
static void MountAppOverlay(const std::filesystem::path& app0_dir, const std::filesystem::path& dir) {
	const int mode = Common::AppOverlaySwitch();
	if (mode == 0) {
		return;
	}
	static constexpr auto tag = "App overlay (KYTY_APP0_OVERLAY=0 turns it off)";
	if (dir.empty()) {
		if (mode == 2) {
			Log::WriteToConsoleAndLog(fmt::format("{}: not used: the game has no title ID\n", tag));
		}
		return;
	}
	(void)app0_dir;
	const auto      text = Common::PathToString(dir);
	std::error_code ec;
	if (!std::filesystem::exists(dir, ec)) {
		if (mode == 2) {
			Log::WriteToConsoleAndLog(fmt::format("{}: {}: not used: no such folder\n", tag, text));
		}
		return;
	}
	const auto result = Libs::LibKernel::FileSystem::MountOverlay(dir, "/app0");
	if (!result.applied) {
		Log::WriteToConsoleAndLog(fmt::format("{}: {}: not used: {}\n", tag, text, result.error));
		return;
	}
	Log::WriteToConsoleAndLog(fmt::format("{}: {}: {} file{}\n", tag, text, result.files.size(),
	                                      result.files.size() == 1 ? "" : "s"));
	for (const auto& f: result.files) {
		Log::WriteToConsoleAndLog(
		    fmt::format("  {} /app0/{} ({} bytes)\n", f.replaces ? "replaces" : "adds    ", f.path, f.size));
	}
	for (const auto& s: result.skipped) {
		Log::WriteToConsoleAndLog(fmt::format("  left out {}\n", s));
	}
}

// Whether this start may have a headset: one is wanted and may come. Where none can come from the title runs as without VR, to the last call. The executable the
// title was started with says whether it supports VR: a second one (LoadExec) goes on with what the first had, and with the headset unplugged if it was.
static void StartVr(const Config::ConfigOptions& cfg, const std::filesystem::path& title, bool second) {
	Config::SetVrEnabled(Libs::Vr::HeadsetMayCome() && Loader::VrForStart(cfg, title)); // (in this order: with nothing of VR open the executable is not read for it)
	if (second && (cfg.vr_enabled || cfg.vr_if_supported)) { // (also when no headset can come: the menu's row says it of the title, and this executable may not name the library)
		Loader::SetTitleSupportsVr(Loader::SupportsVr(title).value_or(false));
	}
	if (Config::VrEnabled() && std::getenv(Libs::Vr::UnpluggedVariable) != nullptr) {
		Libs::Vr::SwitchHeadset(false);
	}
}

static void Init(const RunOptions& options, const std::filesystem::path& param_json,
                 const std::filesystem::path& sce_sys, const std::filesystem::path& overlay,
                 Common::Subsystems& subsystems) {
	EXIT_IF(!Common::Thread::IsMainThread());

	const auto& cfg   = options.config;
	const bool second = !options.title_elf.empty();
	const auto title  = Common::PathToGenericString(second ? options.title_elf : options.elf);

	subsystems.Initialize<Config::Lifecycle>();
	Config::Load(cfg);
	subsystems.Initialize<Log::Lifecycle>();
	// (here: the controllers and the window ask below, long before the title is loaded)
	StartVr(cfg, title.starts_with("/app0/") ? Common::AppFile(options.app0_dir, title.substr(6)) : Common::PathFromUtf8(title), second);

	if (Common::File::IsFileExisting(param_json)) {
		Loader::SystemContentLoadParamSfo(param_json);
	}
	NativeUpscaler::ReadTitleFiles();
	if (cfg.splash_enabled) {
		Libs::Graphics::InitializeSplashScreen(sce_sys, overlay);
	}

	// Initialization order is explicit; destruction is automatic and reversed.
	subsystems.Initialize<Libs::LibKernel::PthreadLifecycle>();
	subsystems.Initialize<Profiler::Lifecycle>();
	subsystems.Initialize<Libs::Network::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::FileSystem::Lifecycle>();
	subsystems.Initialize<Libs::Controller::Lifecycle>();
	subsystems.Initialize<Libs::Audio::Lifecycle>();
	subsystems.Initialize<Libs::Graphics::Lifecycle>();
}

static void LoadElf(const std::filesystem::path& elf, bool dbg_print_reloc = false,
                    const std::filesystem::path& save_name = {}) {
	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();

	auto* program = rt->LoadProgram(
	    Libs::LibKernel::FileSystem::GetRealFilename(Common::PathToGenericString(elf)));

	if (dbg_print_reloc) {
		program->dbg_print_reloc = true;
	}

	if (!save_name.empty()) {
		rt->SaveProgram(program, Libs::LibKernel::FileSystem::GetRealFilename(
		                             Common::PathToGenericString(save_name)));
	}
}

static void Execute(const std::vector<std::filesystem::path>& game_patches) {
	std::thread([game_patches] {
		Common::Singleton<Loader::RuntimeLinker>::Instance()->Execute(game_patches);
	}).detach();
	Libs::Graphics::WindowRun();
	// 0, or after Restart game in the in-game menu the launch wrapper's restart status (it starts the game again).
	const int status = Libs::Graphics::GameExitStatus();
	// (the window's loop ends by the menu, by a signal that SDL takes, or because the window was closed)
	using Libs::Link::Ends;
	NativeUpscaler::GameWillEnd(); // (as in TitleExits)
	(void)Libs::Link::StopWithin(Libs::Link::LEAVE_MS, status != 0 ? Ends::GoesOn : Libs::Graphics::UserLeft() ? Ends::Quit : Ends::Outside);
	NativeUpscaler::GameEnds();
	if (status != 0) {
		Log::WriteToConsoleAndLog(
		    fmt::format("Restart game: exit status {}, the launch wrapper starts the game again\n", status));
		std::fflush(nullptr);
	}
	std::quick_exit(status);
}

int CheckQssr(bool missing) {
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions silent; // (the answer is on stdout: no log of calls between its lines)
	silent.printf_direction = Config::LogDirection::Silent;
	Config::Load(silent);
	subsystems.Initialize<Log::Lifecycle>();
	// The processor alone, whatever the environment says (a game's has this switch on): a game may be running, and its GPU memory is none of this one's business.
	setenv("KYTY_NATIVE_GPU_GEM", "0", 1);
	subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
	Libs::Graphics::ShaderInit(); // (a part of the start of Graphics: the library makes its shaders known when it starts)
	Loader::SymbolDatabase functions;
	Libs::InitAll(&functions);
	return NativeUpscaler::CheckQssr(functions, &Libs::Graphics::NativeGpu::WalkCall, missing);
}

void Run(const RunOptions& options) {
	if (options.app0_dir.empty()) {
		EXIT("app0 directory is required\n");
	}

	if (options.elf.empty()) {
		EXIT("ELF is required\n");
	}

	// The game's own param.json names the overlay folder; the overlay's param.json, pictures and icon then win.
	const auto sce_sys    = options.app0_dir / "sce_sys";
	const auto overlay    = Common::AppOverlayForGame(options.app0_dir);
	auto       param_json = sce_sys / "param.json";
	if (const auto over = Common::AppOverlayFile(overlay, "sce_sys/param.json"); !over.empty()) {
		param_json = over;
	}
	Common::Subsystems subsystems(true);
	Init(options, param_json, sce_sys, overlay, subsystems);
	if (!overlay.empty()) {
		const auto over = Common::AppOverlayFile(overlay, "sce_sys/icon0.png");
		Loader::SystemContentSetIconPath(over.empty() ? sce_sys / "icon0.png" : over);
	}

	NativeUpscaler::TakeQssr(options.app0_dir);
	PrintSystemInfo();
	std::string title_id;
	Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id);
	if (title_id.empty()) {
		std::string content_id;
		if (Loader::SystemContentParamSfoGetString("CONTENT_ID", &content_id) &&
		    content_id.size() == 36 && content_id[6] == '-' && content_id[16] == '_') {
			title_id = content_id.substr(7, 9);
		}
	}
	if (!title_id.empty()) {
		Log::WriteToConsoleAndLog(fmt::format("Title ID: {}\n", title_id));
	}
	if (ProfileCounts::kCounts) {
		Log::WriteToConsoleAndLog("This emulator " KYTY_PROFILE_COUNTS_MARK "\n");
	}
	ProfileCounts::Start(title_id);

	int ok = atexit(KytyClose);
	EXIT_NOT_IMPLEMENTED(ok != 0);
	ok = on_exit(TitleExits, nullptr);
	EXIT_NOT_IMPLEMENTED(ok != 0);

	// Guest threads are still running, so skip KytyClose() and only flush emergency state.
	ok = at_quick_exit(Common::Subsystems::EmergencyShutdownActive);
	EXIT_NOT_IMPLEMENTED(ok != 0);

	// /hostapp mounts the same folder writable.
	Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/app0", true);
	Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/hostapp");
	MountAppOverlay(options.app0_dir, overlay);

	// Homebrew installed under data/homebrew/<title> can read shared assets from /data.
	const auto homebrew = options.app0_dir.parent_path();
	const auto data = homebrew.parent_path();
	if (homebrew.filename() == "homebrew" && data.filename() == "data") {
		Libs::LibKernel::FileSystem::Mount(data, "/data", true);
	}

	MountSandboxDirs();

	Loader::AddContentLoad(options.addcont_dir, options.addcont, title_id);
	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();
	Libs::InitAll(rt->Symbols());

	LoadElf(options.elf);

	Execute(options.game_patches);
}

} // namespace Emulator
