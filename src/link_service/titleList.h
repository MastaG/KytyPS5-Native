#ifndef EMULATOR_SRC_LINK_SERVICE_TITLELIST_H_
#define EMULATOR_SRC_LINK_SERVICE_TITLELIST_H_

#include "protocol/library.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Which titles this machine has: the file titles.json in KytyLink's folder, which the Decky plugin writes (docs/SERVICE.md of the library has its form).
namespace Libs::LinkService {

struct ListedTitle {
	KytyLink::TitleId        id = {};
	std::string              name    = {};   // as it is to be shown
	std::filesystem::path    path    = {};   // a folder or an archive
	std::string              steam   = {};   // the number of its Steam entry; empty: it has none
	std::vector<std::string> options = {};   // for the run script, a word each
	bool                     vr            = false;
	uint64_t                 last_played_s = 0;

	bool operator==(const ListedTitle&) const = default;
};

inline constexpr size_t MOST_LIST_BYTES = size_t {1} << 20u;

// One with something wrong in it is left out, an option that is none of these as well. Nothing: that is no list, and `why` says it.
[[nodiscard]] std::optional<std::vector<ListedTitle>> TitlesFrom(const std::string& text, std::string& why);
// Only one that nobody else can have written.
[[nodiscard]] std::optional<std::vector<ListedTitle>> ReadTitles(const std::filesystem::path& file, std::string& why);

// Another number when a file or folder is another one, or its drive has come or gone. It costs one call of the system.
[[nodiscard]] uint64_t MarkOfFile(const std::filesystem::path& file);
// Puts a number to another one.
[[nodiscard]] constexpr uint64_t Mixed(uint64_t a, uint64_t b) {
	a = (a ^ b) * 0x9e3779b97f4a7c15ull;
	return a ^ (a >> 32u);
}

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_TITLELIST_H_
