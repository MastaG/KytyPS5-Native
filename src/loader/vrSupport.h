#ifndef EMULATOR_INCLUDE_EMULATOR_LOADER_VRSUPPORT_H_
#define EMULATOR_INCLUDE_EMULATOR_LOADER_VRSUPPORT_H_

#include <filesystem>
#include <optional>
#include <string_view>

namespace Config {
struct ConfigOptions;
} // namespace Config

// The one place that says which title supports VR: one whose executable names the headset's library among the modules it
// needs (the one it starts with, when it has several). The emulator asks at its start (--vr-auto), the menu for its row
// (TitleSupportsVr in runtimeLinker.h), the Decky plugin with kyty_emulator --supports-vr.
namespace Loader {

[[nodiscard]] constexpr bool IsHeadsetModule(std::string_view module) {
	return module == "libSceHmd2";
}

// Read from the executable's file, before anything of the title is loaded. Nothing: it cannot be read.
[[nodiscard]] std::optional<bool> SupportsVr(const std::filesystem::path& executable);

// Whether this start is to have a headset: --vr, or --vr-auto and a title that supports VR.
[[nodiscard]] bool VrForStart(const Config::ConfigOptions& options, const std::filesystem::path& executable);

} // namespace Loader

#endif /* EMULATOR_INCLUDE_EMULATOR_LOADER_VRSUPPORT_H_ */
