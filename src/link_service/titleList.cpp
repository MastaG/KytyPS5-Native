#include "link_service/titleList.h"

#include "protocol/text.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <span>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace Libs::LinkService {

namespace {

// The run script's (kytyps5-run.sh). It has others, which are not for a title that is started from afar.
bool IsOption(const std::string& word) {
	return word.find('\0') == std::string::npos && (word == "--keep-steam" || word.starts_with("--console-language=") || word.starts_with("--addcont-dir=/"));
}

bool IsSteamNumber(const std::string& text) {
	uint64_t number        = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
	return error == std::errc {} && end == text.data() + text.size() && number != 0;
}

std::string TextIn(const nlohmann::json& entry, const char* name) {
	const auto it = entry.find(name);
	return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool Read(const nlohmann::json& entry, ListedTitle& title) {
	if (!entry.is_object()) {
		return false;
	}
	const auto id = TextIn(entry, "id"), path = TextIn(entry, "path"), name = TextIn(entry, "name");
	if (id.size() >= title.id.size() || path.empty() || path[0] != '/' || path.find('\0') != std::string::npos) {
		return false;
	}
	id.copy(title.id.data(), id.size());
	if (!KytyLink::IsTitleId(title.id)) {
		return false;
	}
	KytyLink::LibraryText shown {};
	(void)KytyLink::PlainText({reinterpret_cast<const uint8_t*>(name.data()), name.size()}, shown);
	title.name  = shown.data();
	title.path  = path;
	title.steam = TextIn(entry, "steam");
	if (!title.steam.empty() && !IsSteamNumber(title.steam)) {
		return false;
	}
	if (const auto options = entry.find("options"); options != entry.end() && options->is_array()) {
		for (const auto& option: *options) {
			if (auto word = option.is_string() ? option.get<std::string>() : std::string(); IsOption(word)) {
				title.options.push_back(std::move(word));
			}
		}
	}
	const auto vr       = entry.find("vr");
	title.vr            = vr != entry.end() && vr->is_boolean() && vr->get<bool>();
	const auto played   = entry.find("last_played");
	title.last_played_s = played != entry.end() && played->is_number_unsigned() ? played->get<uint64_t>() : 0;
	return true;
}

} // namespace

std::optional<std::vector<ListedTitle>> TitlesFrom(const std::string& text, std::string& why) {
	const auto all    = nlohmann::json::parse(text, nullptr, false);
	const auto titles = all.is_object() ? all.find("titles") : all.end();
	const auto number = all.is_object() ? all.find("version") : all.end();
	if (!all.is_object() || titles == all.end() || !titles->is_array() || number == all.end() || *number != 1) {
		why = "no list of titles";
		return std::nullopt;
	}
	std::vector<ListedTitle> list;
	for (const auto& entry: *titles) {
		ListedTitle title;
		if (list.size() < KytyLink::MOST_TITLES && Read(entry, title) && std::none_of(list.begin(), list.end(), [&](const auto& t) { return t.id == title.id; })) {
			list.push_back(std::move(title));
		}
	}
	return list;
}

std::optional<std::vector<ListedTitle>> ReadTitles(const std::filesystem::path& file, std::string& why) {
	const int   fd = open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat about {};
	std::string text;
	if (fd < 0 || fstat(fd, &about) != 0) {
		why = file.string() + ": " + std::strerror(errno);
	} else if (!S_ISREG(about.st_mode) || (about.st_uid != geteuid() && about.st_uid != 0) || (about.st_mode & 022) != 0) {
		why = file.string() + ": somebody else could have written it";
	} else if (about.st_size > static_cast<off_t>(MOST_LIST_BYTES)) {
		why = file.string() + ": too long";
	} else {
		text.resize(MOST_LIST_BYTES + 1);
		size_t  size = 0;
		ssize_t got  = 0;
		while (size < text.size() && ((got = read(fd, text.data() + size, text.size() - size)) > 0 || (got < 0 && errno == EINTR))) {
			size += static_cast<size_t>(std::max<ssize_t>(got, 0));
		}
		text.resize(size);
		if (got < 0 || size > MOST_LIST_BYTES) {
			why = file.string() + ": cannot be read";
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	if (!why.empty()) {
		return std::nullopt;
	}
	auto list = TitlesFrom(text, why);
	if (!list) {
		why = file.string() + ": " + why;
	}
	return list;
}

uint64_t MarkOfFile(const std::filesystem::path& file) {
	struct stat about {};
	if (stat(file.c_str(), &about) != 0) {
		return 1;
	}
	uint64_t mark = Mixed(about.st_dev, about.st_ino);
	mark          = Mixed(mark, static_cast<uint64_t>(about.st_size));
	mark          = Mixed(mark, static_cast<uint64_t>(about.st_mtim.tv_sec));
	return Mixed(mark, static_cast<uint64_t>(about.st_mtim.tv_nsec));
}

} // namespace Libs::LinkService
