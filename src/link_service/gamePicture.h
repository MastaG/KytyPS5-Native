#ifndef EMULATOR_SRC_LINK_SERVICE_GAMEPICTURE_H_
#define EMULATOR_SRC_LINK_SERVICE_GAMEPICTURE_H_

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace Libs::LinkService {

// `kyty_emulator --zar-cat <dir|zar> <file> <w>x<h>`: one of the game's pictures (PNG, or DDS in BC7) to `out` as a PNG, no larger than that and in its own shape. For the Decky plugin, which has
// nothing that reads a DDS. The file is the one that the game would get, as with --zar-cat. What the program then ends with: 0; 1: no such picture, and stderr says why; 2: that is no size.
int WriteGamePicture(const std::filesystem::path& game, std::string_view file, std::string_view size, std::FILE* out);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_GAMEPICTURE_H_
