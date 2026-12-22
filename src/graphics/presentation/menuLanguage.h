#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_MENULANGUAGE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_MENULANGUAGE_H_

#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

// The Home menu's "Language" row (Console tab): the console language this game runs in, kept in the same file the
// run script reads and the Decky plugin writes, ~/.config/KytyPS5-Native/language/<title id> (one line, the
// language's code). The file is found from the menu file's path (KYTY_MENU_SETTINGS = .../menu/<title id>). The
// game reads its language once, so a choice applies at the next start. Header only, no emulator state: tested alone.
namespace Libs::Graphics::MenuLanguage {

struct Entry {
	std::string_view code, name;
};
// Kyty's console languages in their order (common/localization.cpp; the run script's CONSOLE_LOCALES).
inline constexpr std::array<Entry, 31> kLanguages = {{
    {"ja-JP", "Japanese"},          {"en-US", "English (US)"},      {"fr-FR", "French"},           {"es-ES", "Spanish"},
    {"de-DE", "German"},            {"it-IT", "Italian"},           {"nl-NL", "Dutch"},            {"pt-PT", "Portuguese"},
    {"ru-RU", "Russian"},           {"ko-KR", "Korean"},            {"zh-Hant", "Chinese (Traditional)"},
    {"zh-Hans", "Chinese (Simplified)"},                            {"fi-FI", "Finnish"},          {"sv-SE", "Swedish"},
    {"da-DK", "Danish"},            {"no-NO", "Norwegian"},         {"pl-PL", "Polish"},           {"pt-BR", "Portuguese (Brazil)"},
    {"en-GB", "English (UK)"},      {"tr-TR", "Turkish"},           {"es-419", "Spanish (Latin America)"},
    {"ar-AE", "Arabic"},            {"fr-CA", "French (Canada)"},   {"cs-CZ", "Czech"},            {"hu-HU", "Hungarian"},
    {"el-GR", "Greek"},             {"ro-RO", "Romanian"},          {"th-TH", "Thai"},             {"vi-VN", "Vietnamese"},
    {"id-ID", "Indonesian"},        {"uk-UA", "Ukrainian"},
}};

// The game's language file for a menu file path; empty when the path is not .../menu/<title id>.
[[nodiscard]] inline std::filesystem::path FileFor(const char* menu_settings) {
	if (menu_settings == nullptr || menu_settings[0] == '\0') return {};
	const std::filesystem::path menu(menu_settings);
	if (!menu.has_filename() || menu.parent_path().filename() != "menu") return {};
	return menu.parent_path().parent_path() / "language" / menu.filename();
}

// The language the file holds: its index in kLanguages, or -1 (no file, or a word that is no console language).
[[nodiscard]] inline int Read(const std::filesystem::path& file) {
	if (file.empty()) return -1;
	std::FILE* f = std::fopen(file.c_str(), "r");
	if (f == nullptr) return -1;
	char   line[32] {};
	size_t n = std::fread(line, 1, sizeof(line) - 1, f);
	std::fclose(f);
	std::string word(line, n);
	if (const auto end = word.find_first_of(" \t\r\n"); end != std::string::npos) word.resize(end);
	for (size_t i = 0; i < kLanguages.size(); i++) {
		if (word == kLanguages[i].code) return static_cast<int>(i);
	}
	return -1;
}

// Writes the choice (index in kLanguages), or removes the file for -1 (the default applies again). False on failure.
inline bool Write(const std::filesystem::path& file, int index) {
	if (file.empty() || index >= static_cast<int>(kLanguages.size())) return false;
	std::error_code ec;
	if (index < 0) {
		std::filesystem::remove(file, ec);
		return !ec;
	}
	std::filesystem::create_directories(file.parent_path(), ec);
	const std::filesystem::path tmp = file.string() + ".tmp";
	std::FILE*                  f   = std::fopen(tmp.c_str(), "w");
	if (f == nullptr) return false;
	const auto& code = kLanguages[static_cast<size_t>(index)].code;
	const bool  ok   = std::fprintf(f, "%.*s\n", static_cast<int>(code.size()), code.data()) > 0;
	if (std::fclose(f) != 0 || !ok) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	std::filesystem::rename(tmp, file, ec);
	return !ec;
}

} // namespace Libs::Graphics::MenuLanguage

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_MENULANGUAGE_H_ */
