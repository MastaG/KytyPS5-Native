#include "graphics/picture/control/optionValues.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string_view>

namespace Picture::Control {

namespace RR = RenderResolution;

namespace {
constexpr auto& kUpscalers = Catalog::kOptions_upscaler;
constexpr auto& kFrameGens = Catalog::kOptions_framegen;
// What the player sees of each, and how it runs: the same ones, in the same order. `rows`: how many of these the player sees.
template <size_t N, class Description, size_t M>
constexpr bool SameKeys(const Catalog::Option (&options)[N], const Description (&descriptions)[M], size_t rows = M) {
	return N == rows && std::equal(std::begin(options), std::end(options), std::begin(descriptions),
	                               [](const auto& o, const auto& d) { return std::string_view(o.value) == d.key; });
}
static_assert(SameKeys(kUpscalers, Upscale::kUpscalers, Upscale::kInTheRow), "beta/image-options.json and upscale/upscalers.h");
// And where its library can be missing, the player is told so.
static_assert(std::equal(std::begin(kUpscalers), std::end(kUpscalers), std::begin(Upscale::kUpscalers),
                         [](const auto& o, const auto& d) { return (o.missing[0] != '\0') == (d.comes != Upscale::Library::WithTheHelper); }));
static_assert(SameKeys(kFrameGens, FrameGen::kModes), "beta/image-options.json and framegen/generators.h");
// And one that needs files of its own says so when they are not there.
static_assert(std::equal(std::begin(kFrameGens), std::end(kFrameGens), std::begin(FrameGen::kModes),
                         [](const auto& o, const auto& m) { return (o.missing[0] != '\0') == Of(m.maker).own_files; }));

// The option of a kind; the row's first for a number that is none.
template <class Kind, size_t N>
const Catalog::Option& OptionOf(const Catalog::Option (&options)[N], Kind kind) {
	return options[kind < Kind::Count ? static_cast<size_t>(kind) : 0];
}
template <class Kind, size_t N>
Kind KindOf(const Catalog::Option (&options)[N], const std::string& key) {
	for (size_t i = 0; i < N; i++) {
		if (key == options[i].value) return static_cast<Kind>(i);
	}
	return Kind {};
}
} // namespace

const char* UpscalerName(UpscalerKind upscaler) {
	const char* const without_row = Upscale::Of(upscaler).without_row;
	return without_row != nullptr ? without_row : OptionOf(kUpscalers, upscaler).label;
}
const char* FrameGenName(FrameGenMode mode) { return OptionOf(kFrameGens, mode).label; }
const char* UpscalerKey(UpscalerKind upscaler) { return Upscale::Of(upscaler).key; }
const char* FrameGenKey(FrameGenMode mode) { return OptionOf(kFrameGens, mode).value; }
UpscalerKind UpscalerOfKey(const std::string& key) {
	const auto it = std::find_if(std::begin(Upscale::kUpscalers), std::end(Upscale::kUpscalers), [&](const auto& d) { return key == d.key; });
	return it != std::end(Upscale::kUpscalers) ? it->kind : UpscalerKind::Game;
}
FrameGenMode FrameGenOfKey(const std::string& key) { return key == "auto" ? FrameGenMode::Fsr3 : KindOf<FrameGenMode>(kFrameGens, key); }

int SharpenOf(const std::string& value) {
	if (value == "off") return 0;
	char*      end = nullptr;
	const long n   = std::strtol(value.c_str(), &end, 10);
	return !value.empty() && end != nullptr && *end == '\0' && n >= 1 && n <= 10 ? static_cast<int>(n) : -1;
}
std::string SharpenValue(int s) {
	return s < 0 ? "game" : s == 0 ? "off" : std::to_string(std::min(s, 10));
}
int SharpenFromUpscalerSharpness(const std::string& value) {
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
	const bool kyty = set(upscaler) && UpscalerOfKey(upscaler) != UpscalerKind::Game;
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
