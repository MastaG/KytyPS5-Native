#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUEVERYGAME_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUEVERYGAME_H_

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

// Home menu rows kept for every game (Console tab: Pause in menu, Headphones): their value lives in
// ~/.config/KytyPS5-Native/env-default, the file of NAME=VALUE lines the Decky plugin's page for every game writes and
// the run script reads at each start, so the menu and the plugin show one value. Found from the menu file's path
// (KYTY_MENU_SETTINGS = <that folder>/menu/<title id>). A value in a game's own env file wins for that game: the run
// script names those in KYTY_EVERY_GAME_OVERRIDDEN and the row is greyed. Header only.
namespace Libs::Graphics::MenuEveryGame {

constexpr size_t kMaxBytes = 1u << 20; // (the run script reads no more of the file either)

[[nodiscard]] inline std::filesystem::path FileFor(const char* menu_settings) {
	if (menu_settings == nullptr || menu_settings[0] == '\0') return {};
	const std::filesystem::path menu(menu_settings);
	if (!menu.has_filename() || menu.parent_path().filename() != "menu") return {};
	return menu.parent_path().parent_path() / "env-default";
}

// True when `line` sets `name` (spaces around the name allowed, as the run script reads it; a comment line does not).
[[nodiscard]] inline bool LineSets(const std::string& line, const char* name) {
	const size_t at = line.find_first_not_of(" \t");
	const size_t n  = std::strlen(name);
	if (at == std::string::npos || line.compare(at, n, name) != 0) return false;
	const size_t eq = line.find_first_not_of(" \t", at + n);
	return eq != std::string::npos && line[eq] == '=';
}

// Writes NAME=`value`, or takes the name's lines out when it is empty, keeping every other line as it is.
// False: no file path, the file is too large, or it could not be written.
inline bool SetValue(const std::filesystem::path& file, const char* name, const std::string& value) {
	if (file.empty()) return false;
	std::vector<std::string> lines;
	if (std::FILE* f = std::fopen(file.c_str(), "r"); f != nullptr) {
		std::string text;
		char        buf[4096];
		size_t      got = 0;
		while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() <= kMaxBytes) text.append(buf, got);
		std::fclose(f);
		if (text.size() > kMaxBytes) return false;
		for (size_t at = 0; at < text.size();) {
			const size_t end = text.find('\n', at);
			std::string  l   = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
			if (!l.empty() && l.back() == '\r') l.pop_back();
			if (!LineSets(l, name)) lines.push_back(std::move(l));
			if (end == std::string::npos) break;
			at = end + 1;
		}
	}
	if (!value.empty()) lines.push_back(std::string(name) + "=" + value);
	std::error_code             ec;
	const std::filesystem::path tmp = file.string() + ".menu-tmp";
	std::FILE*                  f   = std::fopen(tmp.c_str(), "w");
	if (f == nullptr) return false;
	bool ok = true;
	for (const auto& l: lines) ok = ok && std::fprintf(f, "%s\n", l.c_str()) >= 0;
	if (std::fclose(f) != 0 || !ok) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	std::filesystem::rename(tmp, file, ec);
	return !ec;
}

// NAME=1 or NAME=0 when `on` differs from Kyty's own default (`def`), no line when it is the default.
inline bool Set(const std::filesystem::path& file, const char* name, bool on, bool def) {
	return SetValue(file, name, on == def ? "" : on ? "1" : "0");
}

// True when `name` is in the comma-separated list (KYTY_EVERY_GAME_OVERRIDDEN).
[[nodiscard]] inline bool Overridden(const char* list, const char* name) {
	if (list == nullptr) return false;
	const size_t n = std::strlen(name);
	for (const char* p = list; *p != '\0';) {
		const char*  e   = std::strchr(p, ',');
		const size_t len = e != nullptr ? static_cast<size_t>(e - p) : std::strlen(p);
		if (len == n && std::strncmp(p, name, n) == 0) return true;
		if (e == nullptr) break;
		p = e + 1;
	}
	return false;
}

} // namespace Libs::Graphics::MenuEveryGame

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUEVERYGAME_H_ */
