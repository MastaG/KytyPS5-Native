#ifndef KYTY_COMMON_ADDITIONAL_CONTENT_H_
#define KYTY_COMMON_ADDITIONAL_CONTENT_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Common {

struct AddContentEntry {
	std::string           content_id {};
	std::string           entitlement_label {};
	std::filesystem::path mount_dir {}; // Empty for an add-on without extra data.
	std::string           title {};
	// What the game is told of it, where its title's shipped data says so; else by whether it has extra data.
	std::optional<uint32_t> package_type {};
	std::optional<uint32_t> download_status {};
};

// Finds packages for this title, deduplicated by entitlement label.
std::vector<AddContentEntry> FindAddContent(const std::filesystem::path& dir,
                                            const std::string&           title_id);

// Parses a user add-on: "LABEL" without extra data, or "LABEL=DIR" with its data in DIR.
std::optional<AddContentEntry> ParseAddContent(std::string_view value);

// The add-ons without extra data that a title's shipped file (title-defaults) says the game is to be told it owns:
//   "addcont": [{"label": "ABC-12", "package_type": 3, "download_status": 4}, ...]
// `problem` says what in the file could not be read; those entries are left out.
std::vector<AddContentEntry> ReadShippedAddContent(const std::filesystem::path& file, std::string* problem);

} // namespace Common

#endif /* KYTY_COMMON_ADDITIONAL_CONTENT_H_ */
