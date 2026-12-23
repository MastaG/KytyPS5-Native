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
} // namespace

bool MigrateMenu(MenuLines* lines, int ps5_h) {
	if (lines == nullptr) return false;
	const char* up_sharpness = Last(*lines, "KYTY_UPSCALER_SHARPNESS");
	const char* postfx       = Last(*lines, "KYTY_POSTFX_SHARPEN");
	const char* preset       = ps5_h > 0 ? Last(*lines, "KYTY_UPSCALE_PRESET") : nullptr; // (else the engine still reads that line)
	if (up_sharpness == nullptr && postfx == nullptr && preset == nullptr) return false;
	MenuLines add;
	if (Last(*lines, "KYTY_SHARPEN") == nullptr && (up_sharpness != nullptr || postfx != nullptr)) {
		add.emplace_back("KYTY_SHARPEN", SharpenValue(StartSharpen(nullptr, Last(*lines, "KYTY_UPSCALER"), up_sharpness, postfx)));
	}
	if (preset != nullptr && Last(*lines, "KYTY_RENDER_RESOLUTION") == nullptr) {
		const RR::Choice c = PresetChoice(preset, ps5_h, {std::begin(RR::kScaleSteps), std::end(RR::kScaleSteps)});
		if (c.kind != RR::Kind::Default) add.emplace_back("KYTY_RENDER_RESOLUTION", RR::Key(c));
	}
	const bool preset_moves = preset != nullptr;
	std::erase_if(*lines, [preset_moves](const auto& l) {
		return l.first == "KYTY_UPSCALER_SHARPNESS" || l.first == "KYTY_POSTFX_SHARPEN" || (preset_moves && l.first == "KYTY_UPSCALE_PRESET");
	});
	lines->insert(lines->end(), add.begin(), add.end());
	return true;
}

} // namespace Picture::Control
