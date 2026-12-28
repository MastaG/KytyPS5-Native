#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUVR_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUVR_H_

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

// The Home menu's "VR headset" row (Console tab): whether this game finds a headset, kept in the same file the run
// script reads and the Decky plugin writes, ~/.config/KytyPS5-Native/vr/<title id> (one line, automatic or off; "on" is
// what automatic was called before). The file is found from the menu file's path (KYTY_MENU_SETTINGS =
// .../menu/<title id>). In a game that was started with VR the row plugs the headset in and out as well. Header only, no
// emulator state: tested alone.
namespace Libs::Graphics::MenuVr {

enum class Choice { None, Off, Automatic }; // None: no file, or a word that is neither.

// Without a choice a title that supports VR (loader/vrSupport.h) is on Automatic, any other on Off.
[[nodiscard]] inline bool IsAutomatic(Choice choice, bool supports_vr) {
	return choice == Choice::Automatic || (choice == Choice::None && supports_vr);
}

[[nodiscard]] inline Choice FromWord(std::string_view word) {
	return word == "automatic" || word == "on" ? Choice::Automatic : word == "off" ? Choice::Off : Choice::None;
}

// The game's file for a menu file path; empty when the path is not .../menu/<title id>.
[[nodiscard]] inline std::filesystem::path FileFor(const char* menu_settings) {
	if (menu_settings == nullptr || menu_settings[0] == '\0') return {};
	const std::filesystem::path menu(menu_settings);
	if (!menu.has_filename() || menu.parent_path().filename() != "menu") return {};
	return menu.parent_path().parent_path() / "vr" / menu.filename();
}

[[nodiscard]] inline Choice Read(const std::filesystem::path& file) {
	if (file.empty()) return Choice::None;
	std::FILE* f = std::fopen(file.c_str(), "r");
	if (f == nullptr) return Choice::None;
	char   line[16] {};
	size_t n = std::fread(line, 1, sizeof(line) - 1, f);
	std::fclose(f);
	const std::string_view word(line, n);
	return FromWord(word.substr(0, word.find_first_of(" \t\r\n")));
}

// What this start was given, by the run script's variables and Config::VrEnabled.
struct Start {
	Choice setting;  // KYTY_VR_SETTING. None as well for Off with KytyLink off: such a start has nothing of VR in it.
	bool   link;     // a link was meant to be opened, or would have been without the Off. Else KytyLink is off, and the setting does nothing.
	bool   vr;       // it may have a headset
	bool   launcher; // since the launcher's own arguments have --vr, whatever the setting says: the next one may, too
};

// vr_link: "1" with KytyLink, else KYTY_VR_LINK. launcher: KYTY_VR_LAUNCHER, set where the rest does not tell it.
[[nodiscard]] inline Start Started(bool vr, const char* vr_setting, const char* vr_link, const char* launcher) {
	const auto setting = FromWord(vr_setting != nullptr ? vr_setting : "");
	const bool link    = setting == Choice::Off || (vr_link != nullptr && vr_link[0] != '\0');
	return {setting, link, vr, vr && (launcher != nullptr || !link || setting == Choice::Off)};
}

struct State {
	bool automatic; // the row's value: in a start with VR whether the headset is plugged in, else the choice
	bool waits;     // the next start will be another one
};

// `chosen` is read anew each time: the Decky plugin may have changed it since the start. plugged_in: HeadsetSwitchedOn.
[[nodiscard]] inline State Look(Choice chosen, const Start& start, bool supports_vr, bool plugged_in) {
	const bool next = IsAutomatic(chosen, supports_vr);
	if (!start.vr) return {next, start.link && next != IsAutomatic(start.setting, supports_vr)};
	return {plugged_in, (next || start.launcher) != plugged_in};
}

// False on failure.
inline bool Write(const std::filesystem::path& file, bool automatic) {
	if (file.empty()) return false;
	std::error_code ec;
	std::filesystem::create_directories(file.parent_path(), ec);
	const std::filesystem::path tmp = file.string() + ".tmp";
	std::FILE*                  f   = std::fopen(tmp.c_str(), "w");
	if (f == nullptr) return false;
	const bool ok = std::fputs(automatic ? "automatic\n" : "off\n", f) >= 0;
	if (std::fclose(f) != 0 || !ok) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	std::filesystem::rename(tmp, file, ec);
	return !ec;
}

} // namespace Libs::Graphics::MenuVr

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENUVR_H_ */
