#ifndef KYTY_LOADER_GAME_PATCH_H_
#define KYTY_LOADER_GAME_PATCH_H_

#include "common/common.h"

#include <filesystem>
#include <cstddef>
#include <string>
#include <vector>

namespace Loader {

struct Program;

namespace GamePatch {

// The menu reads immutable snapshots, never directly modifies guest addresses.
struct CheatInfo {
    std::string name;
    bool enabled = false;       // desired selection, also saved for next launch
    bool applied = false;       // currently active in the running game
    bool live = false;          // verified one-byte reversible patch
    std::string refused;        // why it is not applied in this start though it was chosen, for the player; empty: it is, or was not chosen
    std::string note;           // what the patch file says it does; empty: nothing
};
struct CheatToggleResult {
    bool ok = false;
    bool live = false;
    std::string message;
};
[[nodiscard]] std::vector<CheatInfo> ListCheats();
[[nodiscard]] std::string CheatStatus();
// The names of the patches that are on and that one of Kyty's own fixes kept out of this start, once; empty: none. Any thread.
[[nodiscard]] std::string TakeNotice();
[[nodiscard]] CheatToggleResult ToggleCheat(size_t index);

bool Apply(const std::filesystem::path& plan_path, Program* main_program,
           const std::vector<Program*>& programs);
bool ApplyPending(Program* program);
// KYTY_PATCH_UNUSED (kytyps5-run.sh sets it): a patch file that came with Kyty and is not used, because the player or the Decky plugin has one for the
// game (used; empty: the plugin's is for another version and was left out by the run script, so no file is in use). Its patches that are on from the start are listed as not applied. After Apply.
void ListUnused(const std::filesystem::path& used);
void Clear();

} // namespace GamePatch

} // namespace Loader

#endif // KYTY_LOADER_GAME_PATCH_H_
