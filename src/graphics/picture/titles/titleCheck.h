// Whether the running executable is the one its profile was made from. Until that is known, no address of the profile is used.
#pragma once
#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Titles {

// Compares the profile's fingerprint, and the table of render sizes when the profile maps one, with the game's memory. One log line says how
// it ended. For a game thread that is known to run the game's code: the memory is mapped then, and the reads may wait.
bool IsProfiledTitle(const NativeUpscaler::Profiles::TitleProfile& title);

} // namespace Picture::Titles
