#include "graphics/picture/control/menuFile.h"

#include "graphics/picture/control/optionValues.h"
#include "loader/renderResolution.h"

#include <iterator>

namespace Picture::Control {

namespace RR = RenderResolution;

namespace {
const char* Last(const MenuLines& lines, const char* key) { // the last line of a key counts, as in the run script; null: none
	const char* v = nullptr;
	for (const auto& [k, value]: lines) {
		if (k == key) v = value.c_str();
	}
	return v;
}
RR::Choice RenderOfPreset(const std::string& preset, int ps5_h) {
	if (preset == "dynamic") return {RR::Kind::Game, 0}; // (no size of Kyty's: what the game renders by itself)
	return PresetChoice(preset, ps5_h, {std::begin(RR::kScaleSteps), std::end(RR::kScaleSteps)});
}
} // namespace

MenuLines FrameGenLines(const std::array<std::string, 4>& values) {
	MenuLines lines;
	for (size_t i = 0; i < values.size(); i++) {
		for (const char* key: {kFrameGenKeys[i], kFrameGenFormerKeys[i]}) {
			if (!values[i].empty() && key[0] != '\0') lines.emplace_back(key, values[i]);
		}
	}
	return lines;
}

bool MigrateMenu(MenuLines* lines, int ps5_h) {
	if (lines == nullptr) return false;
	const char* up_sharpness = Last(*lines, "KYTY_UPSCALER_SHARPNESS");
	const char* postfx       = Last(*lines, "KYTY_POSTFX_SHARPEN");
	// A preset line stays where the PS5 render height is not known, or the preset is not: the engine still reads that line.
	const char*      preset       = ps5_h > 0 ? Last(*lines, "KYTY_UPSCALE_PRESET") : nullptr;
	const bool       sized        = Last(*lines, "KYTY_RENDER_RESOLUTION") != nullptr;
	const RR::Choice render       = preset != nullptr ? RenderOfPreset(preset, ps5_h) : RR::Choice {};
	const bool       preset_moves = preset != nullptr && (sized || render.kind != RR::Kind::Default);
	if (up_sharpness == nullptr && postfx == nullptr && !preset_moves) return false;
	MenuLines add;
	if (Last(*lines, "KYTY_SHARPEN") == nullptr && (up_sharpness != nullptr || postfx != nullptr)) {
		add.emplace_back("KYTY_SHARPEN", SharpenValue(StartSharpen(nullptr, Last(*lines, "KYTY_UPSCALER"), up_sharpness, postfx)));
	}
	if (preset_moves && !sized) add.emplace_back("KYTY_RENDER_RESOLUTION", RR::Key(render));
	std::erase_if(*lines, [preset_moves](const auto& l) {
		return l.first == "KYTY_UPSCALER_SHARPNESS" || l.first == "KYTY_POSTFX_SHARPEN" || (preset_moves && l.first == "KYTY_UPSCALE_PRESET");
	});
	lines->insert(lines->end(), add.begin(), add.end());
	return true;
}

} // namespace Picture::Control
