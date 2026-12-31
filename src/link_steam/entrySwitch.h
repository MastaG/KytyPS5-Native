#ifndef EMULATOR_SRC_LINK_STEAM_ENTRYSWITCH_H_
#define EMULATOR_SRC_LINK_STEAM_ENTRYSWITCH_H_

#include <filesystem>
#include <fstream>
#include <string>

namespace Libs::LinkSteam {

// The machine's switch for the entry "Steam": a file with the word "on", which the Decky plugin writes. No file and any other word are off, and that is how it is by default: who is paired has all of
// Steam by it, the shop included. The service asks it before it offers and starts the entry, and the entry as long as it runs.
[[nodiscard]] inline std::filesystem::path SwitchIn(const std::filesystem::path& folder) {
	return folder / "kytylink-steam";
}
[[nodiscard]] inline bool IsSwitchedOn(const std::filesystem::path& file) {
	std::string word;
	std::ifstream(file) >> word;
	return word == "on";
}

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_ENTRYSWITCH_H_
