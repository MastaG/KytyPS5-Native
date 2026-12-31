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
    bool replaces = false;      // of the player's own file, and Kyty's file has one of this name, which is not used or listed
    std::string note;           // what the patch file says it does; empty: nothing
};
struct CheatToggleResult {
    bool ok = false;
    bool live = false;
    std::string message;
};
[[nodiscard]] std::vector<CheatInfo> ListCheats();
[[nodiscard]] std::string CheatStatus();
// The names of the patches that are on and that one of Kyty's own fixes or another file's patch kept out of this start, once; empty: none. Any thread.
[[nodiscard]] std::string TakeNotice();
// The names of the .xml files that could not be used at all, once; empty: none. The title runs without them. Any thread.
[[nodiscard]] std::string TakeUnread();
[[nodiscard]] CheatToggleResult ToggleCheat(size_t index);

// Patch files, each for the same title, in the order in which they are applied: what comes with Kyty, then the player's. A patch that needs a place of an earlier
// file's is left out and says so. One that a later .xml file has too, by its name, is left to that file and not listed. False: the title must not run.
bool Apply(const std::vector<std::filesystem::path>& files, Program* main_program, const std::vector<Program*>& programs);
bool ApplyPending(Program* program);
void Clear();

} // namespace GamePatch

} // namespace Loader

#endif // KYTY_LOADER_GAME_PATCH_H_
