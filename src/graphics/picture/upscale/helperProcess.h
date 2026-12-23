// The upscaler's helper program as a process: which files it needs, its start, how it ended, and which of its shader sets FSR 4 took.
#pragma once
#include "common/childLauncher.h"
#include "graphics/picture/upscale/sessionState.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Picture::Upscale {

struct HelperPaths { // (unset is not the same as empty)
	std::optional<std::string> home;            // KYTY_HLX_HOME: helper/, dlls/, wine-prefix/, cache/, logs/
	std::optional<std::string> proton;          // KYTY_HLX_PROTON
	std::optional<std::string> runtime_dir;     // XDG_RUNTIME_DIR
	std::optional<std::string> external_socket; // KYTY_HLX_SOCKET: a helper somebody else has started
};

const char* HelperName(Network network);
bool        HlxDlssMissing(const HelperPaths& paths);
bool        HlxFullMissing(const HelperPaths& paths);
bool        HlxNotSetUp(const HelperPaths& paths);
std::string SpawnHlxServer(const HelperPaths& paths, Network network, const std::vector<std::string>& environment, Common::ChildLauncher::Child* child);
bool        EndedForMemory(int wait_status);
void        HlxTierStart(const HelperPaths& paths, int64_t spawn_time);
void        HlxTierStop();
std::string HlxTierNote();

} // namespace Picture::Upscale
