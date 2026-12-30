#include "graphics/picture/titles/ownUpscaler.h"

#include <algorithm>
#include <fstream>

#include "graphics/picture/facts/json.h"

namespace Picture::Titles {

OwnUpscaler FindOwnUpscaler(const Facts::TitleProfile& profile, bool pssr_route) {
	if (pssr_route) return OwnUpscaler::None;
	return profile.fsr3 ? OwnUpscaler::Fsr3 : profile.taa ? OwnUpscaler::Taa : OwnUpscaler::NotKnown;
}

std::string ReadOwnUpscaler(const std::filesystem::path& title_defaults, std::string* problem) {
	if (title_defaults.empty()) return "";
	std::ifstream in(title_defaults, std::ios::binary);
	const auto    root = Facts::Json::parse(in, nullptr, false);
	if (!root.is_object()) {
		*problem = "the file is not a JSON object";
		return "";
	}
	const auto entry = root.find("own_upscaler");
	if (entry == root.end()) return "";
	const auto name = entry->is_string() ? entry->get<std::string>() : std::string();
	if (name.empty() || name.size() > 12 || !std::ranges::all_of(name, [](char c) { return c >= ' ' && c <= '~'; })) {
		*problem = "\"own_upscaler\" is not a name of 1 to 12 plain characters";
		return "";
	}
	return name;
}

std::string OwnUpscalerLabel(OwnUpscaler found, const std::string& said) {
	if (found == OwnUpscaler::None) return "";
	const std::string name = !said.empty() ? said : found == OwnUpscaler::Taa ? "TAA" : found == OwnUpscaler::Fsr3 ? "FSR 3" : "";
	return name.empty() ? "" : name + " (game)";
}

} // namespace Picture::Titles
