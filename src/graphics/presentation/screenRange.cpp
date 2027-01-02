#include "graphics/presentation/screenRange.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace Libs::VideoOut::Vrr {

namespace {

// At most `most` bytes of a file; empty when it cannot be read.
std::vector<uint8_t> Bytes(const std::filesystem::path& path, size_t most) {
	std::vector<uint8_t> bytes(most);
	std::FILE*           f = std::fopen(path.string().c_str(), "rb");
	if (f == nullptr) return {};
	bytes.resize(std::fread(bytes.data(), 1, most, f));
	std::fclose(f);
	return bytes;
}
bool Says(const std::filesystem::path& path, std::string_view word) {
	const auto bytes = Bytes(path, 32);
	auto       text  = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	while (!text.empty() && (text.back() == '\n' || text.back() == '\0')) text.remove_suffix(1);
	return text == word;
}

} // namespace

Screens ReadScreens(const char* folder) {
	constexpr size_t         MOST_EDID = 256 * EDID_BLOCK;
	Screens                  found;
	std::vector<std::string> names; // (in the same order every time, so that an unchanged answer compares as one)
	std::error_code          error;
	for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
		auto name = it->path().filename().string();
		if (name.starts_with("card") && name.find('-') != std::string::npos) names.push_back(std::move(name));
	}
	std::sort(names.begin(), names.end());
	for (const auto& name: names) {
		const auto path = std::filesystem::path(folder) / name;
		if (!Says(path / "status", "connected") || !Says(path / "enabled", "enabled")) continue;
		const auto range = RangeOfEdid(Bytes(path / "edid", MOST_EDID));
		if (found.on++ == 0) {
			found.range = range;
			std::snprintf(found.name, sizeof(found.name), "%s", name.c_str() + name.find('-') + 1);
		} else if (found.range.min_hz != range.min_hz || found.range.max_hz != range.max_hz) { // (each may say it in another place)
			found.differ = true;
		}
	}
	if (found.differ) found.range = {};
	return found;
}

} // namespace Libs::VideoOut::Vrr
