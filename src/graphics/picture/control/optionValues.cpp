#include "graphics/picture/control/optionValues.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>

namespace Picture::Control {

namespace RR = RenderResolution;

namespace {
constexpr const char* kUpscalerValues[] = {"game", "fsr3", "hlx_fsr4", "hlx_fsr4_full", "hlx_dlss_e"};
static_assert(std::size(kUpscalerValues) == static_cast<size_t>(Upscaler::Count));
} // namespace

Upscaler UpscalerOf(const std::string& value) {
	for (int i = 0; i < static_cast<int>(Upscaler::Count); i++) {
		if (value == kUpscalerValues[i]) return static_cast<Upscaler>(i);
	}
	return Upscaler::Game;
}
const char* UpscalerValue(Upscaler u) {
	return u < Upscaler::Count ? kUpscalerValues[static_cast<int>(u)] : "game";
}

FrameGen FrameGenOf(const std::string& value) {
	if (value == "fsr3_dynamic") return FrameGen::Fsr3Dynamic;
	if (value == "fsr3" || value == "auto") return FrameGen::Fsr3;
	if (value == "mako") return FrameGen::Mako;
	if (value == "mako_dynamic") return FrameGen::MakoDynamic;
	return FrameGen::Off;
}

int SharpenOf(const std::string& value) {
	if (value == "off") return 0;
	char*      end = nullptr;
	const long n   = std::strtol(value.c_str(), &end, 10);
	return !value.empty() && end != nullptr && *end == '\0' && n >= 1 && n <= 10 ? static_cast<int>(n) : -1;
}
std::string SharpenValue(int s) {
	return s < 0 ? "game" : s == 0 ? "off" : std::to_string(std::min(s, 10));
}
int SharpenFromUpscalerSharpness(const std::string& value) { // as nativeUpscaler.cpp SharpnessFromKey
	if (value == "off") return 0;
	char*        end = nullptr;
	const double x   = std::strtod(value.c_str(), &end);
	if (value.empty() || end == value.c_str() || !std::isfinite(x) || x < 0.0 || x > 1.0) return -1;
	return static_cast<int>(std::lround(x * 10.0));
}
const char* SharpenTarget(int step, bool kyty_upscaler) {
	return step < 0 ? "game" : step == 0 ? "off" : kyty_upscaler ? "upscaler" : "cas";
}
int StartSharpen(const char* sharpen, const char* upscaler, const char* up_sharpness, const char* postfx) {
	const auto set = [](const char* v) { return v != nullptr && *v != '\0'; };
	if (set(sharpen)) return SharpenOf(sharpen);
	const bool kyty = set(upscaler) && UpscalerOf(upscaler) != Upscaler::Game;
	if (set(up_sharpness) && (kyty || !set(postfx))) return SharpenFromUpscalerSharpness(up_sharpness);
	if (set(postfx)) return SharpenFromPostFx(std::atoi(postfx));
	return -1;
}
int SharpenFromPostFx(int v) {
	return v <= 0 ? -1 : std::clamp(static_cast<int>(std::lround(v / 10.0)), 1, 10);
}
int PostFxSharpen(int sharpen) {
	return sharpen <= 0 ? 0 : std::min(sharpen, 10) * 10;
}

RR::Choice PresetChoice(const std::string& preset, int ps5_h, const std::vector<int>& scales) {
	for (const auto& p: Catalog::kPresetHeights) {
		if (preset != p.preset) continue;
		if (ps5_h > 0 && (p.height * 100) % ps5_h == 0 && std::find(scales.begin(), scales.end(), p.height * 100 / ps5_h) != scales.end()) {
			return {RR::Kind::Scale, p.height * 100 / ps5_h};
		}
		return {RR::Kind::Fixed, p.height};
	}
	return {};
}

} // namespace Picture::Control
