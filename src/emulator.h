#ifndef EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_
#define EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_

#include "common/additionalContent.h"
#include "common/emulatorConfig.h"
#include "common/stringUtils.h"

#include <filesystem>
#include <vector>

namespace Emulator {

struct RunOptions {
	Config::ConfigOptions                config;
	std::filesystem::path                app0_dir;
	std::filesystem::path                elf;
	std::filesystem::path                title_elf; // the one the title was started with, when elf is another (LoadExec)
	std::vector<std::filesystem::path>   game_patches; // in the order in which they are applied
	std::filesystem::path                addcont_dir;
	std::vector<Common::AddContentEntry> addcont;
};

void Run(const RunOptions& options);
// kyty_emulator --qssr-check: Kyty's functions and the guest's memory for the QSSR library, and nothing else: no title, no window, no GPU.
// `missing`: with the word "missing" behind it, as Kyty calls it by itself at the start of a game (picture/upscale/qssr/lookByItself.h).
int CheckQssr(bool missing);
int LoadExec(const char* path, const char* const argv[]);

} // namespace Emulator

#endif /* EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_ */
