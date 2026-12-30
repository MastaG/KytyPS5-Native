#ifndef EMULATOR_SRC_LINK_STEAM_SEENSIGN_H_
#define EMULATOR_SRC_LINK_STEAM_SEENSIGN_H_

#include <filesystem>
#include <string>

namespace Libs::LinkSteam {

// For whoever sits at the machine: that an app sees Steam, and which. Kyty has no picture of its own there, so the Decky plugin says it, by the file `kytylink-steam.seen` in $XDG_RUNTIME_DIR: the device's id as in
// link/control.h, or `-` for one that came by the secret, and a new line. It counts only while somebody holds a lock (flock) on it, so nothing is left behind by a crash.
class SeenSign {
public:
	explicit SeenSign(std::filesystem::path file): m_file(std::move(file)) {} // empty: it says nothing
	~SeenSign() { End(); }
	SeenSign(const SeenSign&)            = delete;
	SeenSign& operator=(const SeenSign&) = delete;

	[[nodiscard]] static std::filesystem::path FileIn(const std::filesystem::path& runtime) { return runtime / "kytylink-steam.seen"; }

	[[nodiscard]] bool By(const std::string& device); // from now on. False: it cannot be said
	void               End();

private:
	const std::filesystem::path m_file;
	int                         m_fd = -1;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_SEENSIGN_H_
