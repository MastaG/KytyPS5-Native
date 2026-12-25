#ifndef EMULATOR_SRC_LIBS_SAVEDATAINFO_H_
#define EMULATOR_SRC_LIBS_SAVEDATAINFO_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace Libs::SaveData {

// A saved game as its list shows it, and as a title gets it back (SceSaveDataParam, 0x530 bytes).
struct SaveInfo {
	std::string                  title;
	std::string                  sub_title;
	std::string                  detail;
	int64_t                      mtime = 0; // seconds since 1970, UTC
	std::array<std::byte, 0x530> param {};
};

// False when the save does not exist or its parameters cannot be read. `title_id` empty: the running title's.
bool DescribeSave(int32_t user_id, std::string_view title_id, std::string_view dir_name, SaveInfo* info);

} // namespace Libs::SaveData

#endif // EMULATOR_SRC_LIBS_SAVEDATAINFO_H_
