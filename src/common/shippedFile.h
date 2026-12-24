#ifndef KYTY_COMMON_SHIPPED_FILE_H_
#define KYTY_COMMON_SHIPPED_FILE_H_

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace Common {

// A file of data that Kyty ships for a title: in `folder` beside the program, else in the package's, the order in which the
// run script looks. `variable` names an environment variable that holds another folder to look in alone (the tests).
// Empty when there is none.
inline std::filesystem::path ShippedFile(const char* folder, const char* variable, const std::string& name) {
	std::vector<std::filesystem::path> dirs;
	if (const char* dir = std::getenv(variable); dir != nullptr && dir[0] != '\0') {
		dirs.emplace_back(dir);
	} else {
		std::error_code ec;
		if (const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec); !ec) {
			dirs.push_back(exe.parent_path() / folder);
		}
		dirs.push_back(std::filesystem::path("/usr/share/kytyps5-native") / folder);
	}
	for (const auto& dir: dirs) {
		std::error_code ec;
		if (auto file = dir / name; std::filesystem::is_regular_file(file, ec)) {
			return file;
		}
	}
	return {};
}

// The game's title-defaults file (beta/title-defaults in the source; the README there names its fields).
inline std::filesystem::path TitleDefaultsFile(const std::string& title_id) {
	return ShippedFile("title-defaults", "KYTY_TITLE_DEFAULTS_DIR", title_id + ".json");
}

} // namespace Common

#endif /* KYTY_COMMON_SHIPPED_FILE_H_ */
