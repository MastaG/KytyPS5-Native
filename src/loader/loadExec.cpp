#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "emulator.h"
#include "graphics/native_gpu/nativeOnly.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/settings.h"
#include "libs/hdrCalibrationStore.h"
#include "graphics/presentation/vrInput.h"
#include "kernel/fileSystem.h"
#include "libs/errno.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string_view>
#include <vector>

#include <linux/close_range.h>
#include <unistd.h>

namespace Emulator {

int LoadExec(const char* path, const char* const argv[]) {
	using namespace Libs::SystemService;
	if (path == nullptr || !std::string_view(path).starts_with("/app0/") ||
	    !Common::File::IsFileExisting(Libs::LibKernel::FileSystem::GetRealFilename(path))) {
		return SYSTEM_SERVICE_ERROR_PARAMETER;
	}
	std::vector<std::string> arguments {"--guest-exec", path};
	size_t                   bytes = 0;
	for (size_t i = 0; argv != nullptr && argv[i] != nullptr; ++i) {
		const auto size = strnlen(argv[i], 4096 - bytes) + 1;
		if (size > 4096 - bytes) {
			return SYSTEM_SERVICE_ERROR_PARAMETER;
		}
		bytes += size;
		arguments.emplace_back(argv[i], size - 1);
	}
	// Shown on the console too: the output that follows comes from the new program.
	auto message = fmt::format("LoadExec: switching to {}", path);
	for (size_t i = 2; i < arguments.size(); ++i) {
		message += fmt::format(" \"{}\"", arguments[i]);
	}
	Log::WriteToConsoleAndLog(message + "\n");
	// The new program writes to the same outputs, so everything written so far goes out first.
	// Neither exec nor quick_exit writes out buffered streams.
	Log::Flush();
	std::fflush(nullptr);
	std::ifstream            command("/proc/self/cmdline", std::ios::binary);
	std::vector<std::string> host_arguments;
	for (std::string argument;
	     std::getline(command, argument, '\0') && argument != "--guest-exec";) {
		host_arguments.push_back(std::move(argument));
	}
	if (host_arguments.empty()) {
		return SYSTEM_SERVICE_ERROR_INTERNAL;
	}
	host_arguments.insert(host_arguments.end(), arguments.begin(), arguments.end());
	std::vector<char*> host_argv;
	for (auto& argument: host_arguments) {
		host_argv.push_back(argument.data());
	}
	host_argv.push_back(nullptr);
	// The new program continues this one's log file. It is given its environment explicitly:
	// setenv is not safe while other threads may read the environment.
	const std::string  relaunched       = std::string(Log::RelaunchedVariable) + "=";
	std::string        relaunched_entry = relaunched + "1";
	const std::string  unplugged        = std::string(Libs::Vr::UnpluggedVariable) + "=";
	std::string        unplugged_entry  = unplugged + "1";
	const std::string  app_screen       = std::string(Libs::SystemService::HdrCalibration::Store::AppVariable) + "=";
	const std::string  app_values       = Libs::SystemService::HdrCalibration::Store::AppForNext(); // (before the app is let go)
	std::string        app_screen_entry = app_screen + app_values;
	std::string        goes_on_entry    = std::string(Libs::Link::GOES_ON) + "=1"; // (KytyLink's service hears by it that this is the same title still)
	const std::string  goes_on          = goes_on_entry.substr(0, goes_on_entry.size() - 1);
	std::vector<char*> environment;
	for (char** variable = environ; variable != nullptr && *variable != nullptr; ++variable) {
		if (!std::string_view(*variable).starts_with(relaunched) && !std::string_view(*variable).starts_with(unplugged) &&
		    !std::string_view(*variable).starts_with(app_screen) && !std::string_view(*variable).starts_with(goes_on)) {
			environment.push_back(*variable);
		}
	}
	environment.push_back(relaunched_entry.data());
	if (Libs::Link::On()) {
		environment.push_back(goes_on_entry.data());
	}
	if (Config::VrEnabled() && !Libs::Vr::HeadsetSwitchedOn()) {
		environment.push_back(unplugged_entry.data());
	}
	if (!app_values.empty()) {
		environment.push_back(app_screen_entry.data());
	}
	environment.push_back(nullptr);
	NativeUpscaler::GameWillEnd(); // (as in emulator.cpp, TitleExits)
	(void)Libs::Link::StopWithin(Libs::Link::LEAVE_MS, Libs::Link::Ends::GoesOn); // (while the GPU still works: what it was given for an app is done first)
	NativeUpscaler::GameEnds();
	// The title's native GPU work ends here, as at exit; the new program starts with idle rings.
	Libs::Graphics::NativeGpu::ShadowStopGpu("exec");
	if (close_range(3, ~0u, CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC) == 0) {
		// By the starter that the run script used (tools/bc250-gpu-right): this process has given its right to a GPU queue of high priority up.
		if (const char* starter = std::getenv("KYTY_GPU_RIGHT"); starter != nullptr && starter[0] == '/' && host_argv[0][0] == '/' && access(host_argv[0], X_OK) == 0) {
			std::string        name      = starter;
			std::vector<char*> with_right = host_argv;
			with_right.insert(with_right.begin(), name.data());
			execve(name.c_str(), with_right.data(), environment.data()); // (comes back when it cannot be started)
		}
		execvpe(host_argv[0], host_argv.data(), environment.data());
	}
	const std::string error = std::strerror(errno);
	LOGF("LoadExec failed: %s\n", error.c_str());
	// The GPU work ended above and does not start again in this process.
	Libs::Graphics::NativeGpu::EndWithReason(Libs::Graphics::NativeGpu::kExitExecFailed, "Kyty had to close your game.",
	                                         "Its next program could not be started: " + error, "Anything you hadn't saved is lost.");
}

} // namespace Emulator
