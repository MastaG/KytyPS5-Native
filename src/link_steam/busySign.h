#ifndef EMULATOR_SRC_LINK_STEAM_BUSYSIGN_H_
#define EMULATOR_SRC_LINK_STEAM_BUSYSIGN_H_

#include <filesystem>

namespace Libs::LinkSteam {

// The machine's sign that it is busy with something that nothing may run beside, a measurement for instance: somebody holds a lock (flock) on this file. Who that is and what for is
// nobody's business here. `flock $XDG_RUNTIME_DIR/kytylink.busy COMMAND` gives it for as long as the command runs; when the holder dies the system takes the lock away, so no sign is
// left behind by a crash. (Not `flock -n`: a look here has the lock for a moment itself.)
[[nodiscard]] std::filesystem::path BusyFile(const std::filesystem::path& runtime);
// False also when there is no such file.
[[nodiscard]] bool                  IsBusy(const std::filesystem::path& file);

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_BUSYSIGN_H_
