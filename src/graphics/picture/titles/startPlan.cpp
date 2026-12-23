#include "graphics/picture/titles/startPlan.h"

#include <fstream>
#include <iterator>

#include "graphics/picture/facts/json.h"

namespace Picture::Titles {

int LinesOfPlan(const std::string& text) {
	constexpr int     kOutputs[] = {1080, 1440, 1800, 2160};
	const Facts::Json plan       = Facts::Json::parse(text, nullptr, false);
	uint64_t          named      = 0;
	if (Facts::JU64(Facts::JGet(&plan, "render_preset_reference_height"), &named)) {
		for (const int lines: kOutputs) {
			if (named == static_cast<uint64_t>(lines)) return lines;
		}
	}
	const Facts::Json* changes = Facts::JGet(&plan, "mods");
	if (changes == nullptr || !changes->is_array() || changes->empty()) return kFullLines;
	const std::string name = Facts::JStr(Facts::JGet(&(*changes)[0], "name"));
	for (const int lines: kOutputs) {
		if (name.ends_with(" -> HLX " + std::to_string(lines * 16 / 9) + "x" + std::to_string(lines))) return lines;
	}
	return kFullLines;
}

StartPlan ReadStartPlan(const std::string& file, bool has_plans, bool scaled) {
	if (file.empty() || !has_plans) return {};
	if (!scaled) return {.applied = true};
	std::ifstream in(file);
	return {.applied = true, .lines = LinesOfPlan({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()})};
}

} // namespace Picture::Titles
