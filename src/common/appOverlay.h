#ifndef KYTY_COMMON_APPOVERLAY_H_
#define KYTY_COMMON_APPOVERLAY_H_

// The app overlay (KYTY_APP0_OVERLAY, on by default, =0 turns it off): the folder <TITLE_ID>.overlay beside a game's
// folder or archive mirrors the game's paths; a file in it is used in place of the game's file of the same path and a
// file only in it is added. The guest and the loader get it through FileSystem::MountOverlay (kernel/fileSystem.h).
// These helpers are for the emulator's own reads of the game that do not go through /app0 (sce_sys/param.json, the
// splash pictures, the icon, --zar-cat, --list-activities), so that every reader takes the same file.

#include "common/archive.h"
#include "common/file.h"
#include "common/stringUtils.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace Common {

// 0: off (KYTY_APP0_OVERLAY=0). 1: on, the default. 2: on and asked for (=1): a missing folder is then reported.
inline int AppOverlaySwitch() {
	const char* v = std::getenv("KYTY_APP0_OVERLAY");
	if (v == nullptr || v[0] == '\0') {
		return 1;
	}
	return v[0] == '0' ? 0 : 2;
}

// <folder the game lies in>/<TITLE_ID>.overlay. game: a game folder, an archive file or an archive root ("x.zar!").
inline std::filesystem::path AppOverlayDir(const std::filesystem::path& game, const std::string& title_id) {
	if (title_id.empty()) {
		return {};
	}
	std::error_code ec;
	auto            host = std::filesystem::absolute(IsArchivePath(game) ? GetArchiveHostPath(game) : game, ec).lexically_normal();
	if (!host.has_filename()) {
		host = host.parent_path(); // a folder given with a trailing slash
	}
	return host.parent_path() / (title_id + ".overlay");
}

// The overlay's regular file for a path below the game's root ('/' between components, ASCII case ignored as the
// mounts do); empty when the overlay has none.
inline std::filesystem::path AppOverlayFile(const std::filesystem::path& overlay, std::string_view rel) {
	if (overlay.empty()) {
		return {};
	}
	std::error_code ec;
	auto            at = overlay;
	while (!rel.empty()) {
		const auto cut  = rel.find('/');
		const auto name = rel.substr(0, cut);
		rel.remove_prefix(cut == std::string_view::npos ? rel.size() : cut + 1);
		if (name.empty() || name == ".") {
			continue;
		}
		if (name == "..") {
			return {};
		}
		auto next = at / PathFromUtf8(name);
		if (!std::filesystem::exists(next, ec)) {
			next.clear();
			for (std::filesystem::directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec)) {
				if (EqualNoCase(PathToString(it->path().filename()), name)) {
					next = it->path();
					break;
				}
			}
			if (next.empty()) {
				return {};
			}
		}
		at = next;
	}
	return std::filesystem::is_regular_file(at, ec) ? at : std::filesystem::path {};
}

// The title ID in the game's own sce_sys/param.json ("titleId", else the one inside "contentId"), which names the
// overlay folder. root: a game folder or an archive root. Empty when there is none.
inline std::string GameTitleId(const std::filesystem::path& root) {
	File f;
	if (!f.Open(root / "sce_sys" / "param.json", File::Mode::Read)) {
		return {};
	}
	const uint64_t size = f.Size();
	std::string    text(size <= (1u << 20u) ? static_cast<size_t>(size) : 0, '\0');
	uint32_t       got = 0;
	if (!text.empty()) {
		f.Read(text.data(), static_cast<uint32_t>(text.size()), &got);
	}
	f.Close();
	text.resize(got);
	const auto value = [&text](std::string_view key) -> std::string {
		auto at = text.find(key);
		if (at == std::string::npos) {
			return {};
		}
		at = text.find(':', at + key.size());
		const auto open = at == std::string::npos ? at : text.find('"', at);
		const auto shut = open == std::string::npos ? open : text.find('"', open + 1);
		return shut == std::string::npos ? std::string() : text.substr(open + 1, shut - open - 1);
	};
	auto id = value("\"titleId\"");
	if (id.empty()) {
		const auto content = value("\"contentId\"");
		if (content.size() == 36 && content[6] == '-' && content[16] == '_') {
			id = content.substr(7, 9);
		}
	}
	for (const char c: id) {
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
			return {}; // never a path component that is not a plain title ID
		}
	}
	return id;
}

// The game's overlay folder (existing or not); empty when the switch is off or the game has no title ID.
inline std::filesystem::path AppOverlayForGame(const std::filesystem::path& root) {
	return AppOverlaySwitch() == 0 ? std::filesystem::path {} : AppOverlayDir(root, GameTitleId(root));
}

// The file /app0/<rel> will be, before anything is mounted: the overlay's, else the game's.
inline std::filesystem::path AppFile(const std::filesystem::path& root, std::string_view rel) {
	const auto over = AppOverlayFile(AppOverlayForGame(root), rel);
	return over.empty() ? root / rel : over;
}

} // namespace Common

#endif /* KYTY_COMMON_APPOVERLAY_H_ */
