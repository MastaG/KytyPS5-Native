#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUUSERNAME_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUUSERNAME_H_

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

// The Home menu's "User name" row (Console tab): which PS5 user name games are told, for every game. The same three
// files the run script reads and the Decky plugin writes, in ~/.config/KytyPS5-Native (found from the menu file's
// path, KYTY_MENU_SETTINGS = <that folder>/menu/<title id>):
//   user-name        the typed name (first line): in force when present
//   user-name-steam  empty file: the Steam name of the account last signed in
//   user-name.off    the typed name set aside while Kyty or Steam name is chosen
// The menu has no keyboard: it switches between the three, the name itself is typed in the plugin. The run script
// reads the files at start, so a choice applies at the next start. Header only, no emulator state: tested alone.
namespace Libs::Graphics::MenuUserName {

enum class Mode { Kyty, Steam, Custom };

struct State {
	Mode        mode = Mode::Kyty;
	std::string custom; // the typed name, in force or set aside; empty: none typed yet
};

[[nodiscard]] inline std::filesystem::path FolderFor(const char* menu_settings) {
	if (menu_settings == nullptr || menu_settings[0] == '\0') return {};
	const std::filesystem::path menu(menu_settings);
	if (!menu.has_filename() || menu.parent_path().filename() != "menu") return {};
	return menu.parent_path().parent_path();
}

// A file's first line without control characters and outer blanks (the run script cuts it to 16 bytes itself).
[[nodiscard]] inline std::string FirstLine(const std::filesystem::path& file) {
	std::FILE* f = std::fopen(file.c_str(), "r");
	if (f == nullptr) return {};
	char   line[96] {};
	size_t n = std::fread(line, 1, sizeof(line) - 1, f);
	std::fclose(f);
	std::string s;
	for (size_t i = 0; i < n && line[i] != '\n' && line[i] != '\r'; i++) {
		if (static_cast<unsigned char>(line[i]) >= 0x20 && line[i] != 0x7f) s.push_back(line[i]);
	}
	const auto a = s.find_first_not_of(' ');
	if (a == std::string::npos) return {};
	return s.substr(a, s.find_last_not_of(' ') - a + 1);
}

[[nodiscard]] inline State Read(const std::filesystem::path& folder) {
	State s;
	if (folder.empty()) return s;
	std::error_code ec;
	const auto      typed = FirstLine(folder / "user-name");
	if (!typed.empty()) {
		s.mode   = Mode::Custom;
		s.custom = typed;
		return s;
	}
	s.custom = FirstLine(folder / "user-name.off");
	s.mode   = std::filesystem::exists(std::filesystem::symlink_status(folder / "user-name-steam", ec)) ? Mode::Steam : Mode::Kyty;
	return s;
}

// Kyty, Steam: the typed name is set aside, not deleted. Custom: it comes back; false when none was typed.
inline bool Set(const std::filesystem::path& folder, Mode mode) {
	if (folder.empty()) return false;
	std::error_code ec;
	const auto      name = folder / "user-name", off = folder / "user-name.off", steam = folder / "user-name-steam";
	if (mode == Mode::Custom) {
		if (!FirstLine(name).empty()) return true;
		if (FirstLine(off).empty()) return false;
		std::filesystem::rename(off, name, ec);
		return !ec;
	}
	if (std::filesystem::exists(std::filesystem::symlink_status(name, ec))) {
		std::filesystem::rename(name, off, ec);
		if (ec) return false;
	}
	if (mode == Mode::Steam) {
		std::FILE* f = std::fopen(steam.c_str(), "a");
		if (f == nullptr) return false;
		std::fclose(f);
		return true;
	}
	std::filesystem::remove(steam, ec);
	return !ec;
}

} // namespace Libs::Graphics::MenuUserName

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUUSERNAME_H_ */
