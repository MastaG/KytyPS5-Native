#include "graphics/picture/control/menuFile.h"

#include "graphics/picture/control/optionValues.h"
#include "loader/renderResolution.h"

#include <iterator>
#include <utility>

namespace Picture::Control {

namespace RR = RenderResolution;

bool MigrateMenu(MenuLines* lines, int ps5_h) {
	if (lines == nullptr) return false;
	const auto find = [lines](const char* key) -> const std::string* {
		const std::string* v = nullptr;
		for (const auto& [k, val]: *lines) {
			if (k == key) v = &val; // the last line wins, as in the run script
		}
		return v;
	};
	const std::string* up_sharp = find("KYTY_UPSCALER_SHARPNESS");
	const std::string* cas      = find("KYTY_POSTFX_SHARPEN");
	// A former render preset moves only where its height is a Scale step of a known PS5 render height (ps5_h; today
	// PPSA38500's Live backend); elsewhere (Astro Bot's tiers) it stays as it is: the engine still reads it.
	const std::string* preset   = ps5_h > 0 ? find("KYTY_UPSCALE_PRESET") : nullptr;
	if (up_sharp == nullptr && cas == nullptr && preset == nullptr) return false;
	MenuLines add;
	if (find("KYTY_SHARPEN") == nullptr && (up_sharp != nullptr || cas != nullptr)) {
		const std::string* up = find("KYTY_UPSCALER");
		const auto         c  = [](const std::string* v) { return v != nullptr ? v->c_str() : nullptr; };
		add.emplace_back("KYTY_SHARPEN", SharpenValue(StartSharpen(nullptr, c(up), c(up_sharp), c(cas))));
	}
	if (preset != nullptr && find("KYTY_RENDER_RESOLUTION") == nullptr) {
		std::vector<int> scales(std::begin(RR::kScaleSteps), std::end(RR::kScaleSteps));
		const RR::Choice c = PresetChoice(*preset, ps5_h, scales);
		if (c.kind != RR::Kind::Default) add.emplace_back("KYTY_RENDER_RESOLUTION", RR::Key(c));
	}
	MenuLines out;
	for (auto& l: *lines) {
		if (l.first != "KYTY_UPSCALER_SHARPNESS" && l.first != "KYTY_POSTFX_SHARPEN" && (preset == nullptr || l.first != "KYTY_UPSCALE_PRESET")) {
			out.push_back(std::move(l));
		}
	}
	for (auto& l: add) out.push_back(std::move(l));
	*lines = std::move(out);
	return true;
}

} // namespace Picture::Control
