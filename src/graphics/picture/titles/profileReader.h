// A title's profile from its file (beta/title-profiles; the README there names every field).
//
// The run script picks the file by the title id and version of the game and names it in KYTY_UPSCALER_PROFILE. A title without one has no
// profile: nothing here or elsewhere knows a title by its id.
#pragma once
#include <string>
#include <vector>

#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Titles {

// The schema_version of the files this Kyty comes with (the README there has the list). A field that a shipped title would be worse without raises
// it, in all of them: a file from before then runs with what it has, and the log and the menu say so.
inline constexpr uint64_t kProfileVersion = 3;

// `text`: what is in the file. A profile that cannot be used says why, and holds no facts beside whose it is. `without_effect` gets the fields of
// its `runtime` block that change nothing: unknown ones, and those that do not hold what is meant to be there.
Facts::TitleProfile ParseProfile(const std::string& text, std::vector<std::string>* without_effect = nullptr);

// The same from a file, with its path in the profile.
Facts::TitleProfile LoadProfile(const std::string& path, std::vector<std::string>* without_effect = nullptr);

// The running title's, with log lines that say what was found and which fields have no effect. `file` empty: the title has none. When
// tools/upscaler-scan has left one for it in `folder`, which nobody has chosen yet, a line says so. (From David's 4ed7d8297, ebowwa's PR #20.)
Facts::TitleProfile ProfileOf(const std::string& file, const std::string& folder, const std::string& title_id);

} // namespace Picture::Titles
