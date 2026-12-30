#ifndef EMULATOR_SRC_LINK_STEAM_STEAMPROCESS_H_
#define EMULATOR_SRC_LINK_STEAM_STEAMPROCESS_H_

#include <filesystem>
#include <fstream>
#include <string>

namespace Libs::LinkSteam {

// Steam's own process, as it has written it down itself. 0: it does not run.
inline int SteamProcess(const std::filesystem::path& home) {
	int         process = 0;
	std::string name;
	if (!(std::ifstream(home / ".steam" / "steam.pid") >> process) || process <= 0) {
		return 0;
	}
	std::ifstream("/proc/" + std::to_string(process) + "/comm") >> name;
	return name.starts_with("steam") ? process : 0; // (else the number is an old one, and another program has it by now)
}

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STEAMPROCESS_H_
